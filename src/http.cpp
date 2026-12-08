#include "http.hpp"

#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <charconv>
#include <chrono>
#include <sstream>

Connection::Connection(Socket socket) : socket_(socket) {
#ifdef _WIN32
    const DWORD timeout = 15000;
#else
    const timeval timeout{15, 0};
#endif
    const auto* value = reinterpret_cast<const char*>(&timeout);
    setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, value, sizeof timeout);
    setsockopt(socket_, SOL_SOCKET, SO_SNDTIMEO, value, sizeof timeout);
}

Connection::~Connection() {
#ifdef _WIN32
    closesocket(socket_);
#else
    close(socket_);
#endif
}

int Connection::receive(char* data, int size) const {
    return static_cast<int>(recv(socket_, data, size, 0));
}

bool Connection::send(std::string_view data) const {
    while (!data.empty()) {
        const auto size = static_cast<int>(std::min<std::size_t>(data.size(), 256 * 1024));
        const auto count = ::send(socket_, data.data(), size, 0);
        if (count <= 0) return false;
        data.remove_prefix(static_cast<std::size_t>(count));
    }
    return true;
}

void Connection::finish() const {
    // Send the response and FIN before closing over unread bytes in a rejected request.
#ifdef _WIN32
    if (shutdown(socket_, SD_SEND) != 0) return;
    const DWORD timeout = 200;
#else
    if (shutdown(socket_, SHUT_WR) != 0) return;
    const timeval timeout{0, 200000};
#endif
    if (setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout) != 0) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    char discarded[8192];
    for (int remaining = 256 * 1024; remaining > 0 && std::chrono::steady_clock::now() < deadline;) {
        const auto count = receive(discarded, std::min(remaining, static_cast<int>(sizeof discarded)));
        if (count <= 0) break;
        remaining -= count;
    }
}

std::string_view Request::header(std::string_view name) const {
    const auto found = headers.find(name);
    return found == headers.end() ? std::string_view{} : std::string_view{found->second};
}

std::optional<std::uint64_t> parse_number(std::string_view value) {
    if (value.empty()) return {};
    std::uint64_t number{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) return {};
    return number;
}

namespace {
bool allowed_host(std::string_view host, std::uint16_t port) {
    const auto colon = host.find(':');
    if (colon == host.npos ? port != 80 : parse_number(host.substr(colon + 1)) != port) return false;
    const std::string name{host.substr(0, colon)};
    in_addr address{};
    return name == "localhost" || inet_pton(AF_INET, name.c_str(), &address) == 1;
}

bool parse_header(std::string line, Request& request) {
    const auto colon = line.find(':');
    if (colon == line.npos || colon == 0) return false;
    auto key = line.substr(0, colon);
    for (char& c : key) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-') return false;
    }
    const auto begin = line.find_first_not_of(" \t", colon + 1);
    auto value = begin == line.npos ? std::string{} : line.substr(begin);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
    if (std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; })) return false;
    return request.headers.emplace(std::move(key), std::move(value)).second;
}
}  // namespace

std::optional<Request> read_request(const Connection& connection, std::uint16_t port) {
    constexpr std::size_t max_headers = 16 * 1024;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    std::string bytes;
    auto end = bytes.find("\r\n\r\n");
    while (end == bytes.npos) {
        if (bytes.size() >= max_headers || std::chrono::steady_clock::now() >= deadline) return {};
        char buffer[4096];
        const auto count = connection.receive(buffer, sizeof buffer);
        if (count <= 0) return {};
        bytes.append(buffer, count);
        end = bytes.find("\r\n\r\n");
    }
    if (end >= max_headers) return {};
    const auto first_line = bytes.find("\r\n");
    std::istringstream start{bytes.substr(0, first_line)};
    Request request;
    std::string version;
    start >> request.method >> request.target >> version;
    if (version != "HTTP/1.1" || request.target.empty() || request.target.front() != '/' ||
        request.target.size() > 2048 || request.target.find('#') != request.target.npos ||
        bytes.substr(0, first_line) != request.method + " " + request.target + " HTTP/1.1") return {};

    for (auto offset = first_line + 2; offset < end;) {
        const auto next = bytes.find("\r\n", offset);
        if (!parse_header(bytes.substr(offset, next - offset), request)) return {};
        offset = next + 2;
    }
    if (!allowed_host(request.header("host"), port) || request.headers.contains("transfer-encoding")) return {};
    if (request.headers.contains("content-length")) {
        request.length = parse_number(request.header("content-length"));
        if (!request.length) return {};
    }
    request.initial_body = bytes.substr(end + 4);
    if (request.initial_body.size() > request.length.value_or(0)) return {};
    return request;
}

bool send_headers(const Connection& connection, std::string_view status, std::string_view type,
                  std::uint64_t length, std::string_view extra) {
    std::string headers = "HTTP/1.1 ";
    headers += status;
    headers += "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
               "Referrer-Policy: no-referrer\r\nX-Frame-Options: DENY\r\n"
               "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self'; media-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'\r\n"
               "Content-Type: ";
    headers += type;
    headers += "\r\nContent-Length: " + std::to_string(length) + "\r\n";
    headers += extra;
    headers += "\r\n";
    return connection.send(headers);
}

void respond(const Connection& connection, std::string_view status, std::string_view body,
             std::string_view type, std::string_view extra) {
    if (send_headers(connection, status, type, body.size(), extra)) connection.send(body);
}
