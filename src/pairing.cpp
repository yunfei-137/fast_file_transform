#include "pairing.hpp"
#include "identity.hpp"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <ctime>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
constexpr auto trust_lifetime = std::chrono::days(180);
constexpr auto code_lifetime = 5min;
constexpr auto cookie_prefix = "near_transfer_device=";
constexpr std::size_t max_devices = 128;

std::array<unsigned char, 16> random_bytes() {
    std::array<unsigned char, 16> bytes{};
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        throw std::runtime_error("Cannot create random credentials");
    }
#else
    std::ifstream source("/dev/urandom", std::ios::binary);
    if (!source.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
        throw std::runtime_error("Cannot create random credentials");
    }
#endif
    return bytes;
}

std::string temporary_code() {
    std::uint32_t number;
    do {
        const auto bytes = random_bytes();
        number = (std::uint32_t(bytes[0]) << 16) | (std::uint32_t(bytes[1]) << 8) | bytes[2];
    } while (number >= 16'000'000);
    return std::to_string(1'000'000 + number % 1'000'000).substr(1);
}

std::string token_from(const Request& request) {
    auto cookies = request.header("cookie");
    while (!cookies.empty()) {
        const auto end = cookies.find(';');
        auto cookie = cookies.substr(0, end);
        const auto start = cookie.find_first_not_of(' ');
        if (start != cookie.npos) cookie.remove_prefix(start);
        if (cookie.starts_with(cookie_prefix)) {
            const auto token = cookie.substr(std::string_view(cookie_prefix).size());
            if (token.size() == 32 && token.find_first_not_of("0123456789abcdef") == token.npos) return std::string(token);
        }
        if (end == cookies.npos) break;
        cookies.remove_prefix(end + 1);
    }
    return {};
}

bool valid_record(const fs::path& record) {
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(record, error))) return false;
    const auto created = fs::last_write_time(record, error);
    return !error && fs::file_time_type::clock::now() - created < trust_lifetime;
}

std::string cookie_header(std::string_view token, std::string_view lifetime = {}) {
    return std::string("Set-Cookie: ") + cookie_prefix + std::string(token) +
           "; HttpOnly; SameSite=Strict; Path=/" + std::string(lifetime) + "\r\n";
}

std::string_view device_platform(std::string_view agent) {
    if (agent.find("Android") != agent.npos) return "Android";
    if (agent.find("Windows") != agent.npos) return "Windows";
    if (agent.find("iPhone") != agent.npos || agent.find("iPad") != agent.npos) return "iOS";
    if (agent.find("Macintosh") != agent.npos) return "macOS";
    if (agent.find("Linux") != agent.npos) return "Linux";
    return "Device";
}

std::string client_name(const Request& request) {
    const auto agent = request.header("user-agent");
    const auto fallback = device_platform(agent);
    constexpr std::string_view marker = " NearTransferDevice/";
    const auto found = agent.find(marker);
    if (found == agent.npos) return std::string(fallback);
    auto encoded = agent.substr(found + marker.size());
    encoded = encoded.substr(0, encoded.find(' '));
    std::string name;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] != '%') { name += encoded[i]; continue; }
        if (encoded.size() - i < 3) return std::string(fallback);
        unsigned byte = 0;
        const auto field = encoded.substr(i + 1, 2);
        const auto result = std::from_chars(field.data(), field.data() + field.size(), byte, 16);
        if (result.ec != std::errc{} || result.ptr != field.data() + field.size()) return std::string(fallback);
        name += static_cast<char>(byte);
        i += 2;
    }
    return device_name(name, fallback);
}

bool write_device(const fs::path& path, const DeviceRecord& record) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << record.preference << '\n' << record.platform << '\n' << record.added << '\n' << record.id << '\n' << record.name << '\n';
    file.close();
    return !!file;
}
}  // namespace

std::string random_key() {
    constexpr char hex[] = "0123456789abcdef";
    std::string key;
    for (const auto byte : random_bytes()) {
        key += hex[byte >> 4];
        key += hex[byte & 15];
    }
    return key;
}

Pairing::Pairing(fs::path directory) : directory_(std::move(directory)) {}

void Pairing::rotate_code(Clock::time_point now) {
    std::string next;
    do { next = temporary_code(); } while (next == code_);
    code_ = std::move(next);
    expires_ = now + code_lifetime;
    std::cout << "Pairing code: " << code_ << '\n' << std::flush;
}

void Pairing::refresh_code() {
    std::lock_guard lock(mutex_);
    if (const auto now = Clock::now(); now >= expires_) rotate_code(now);
}

bool Pairing::authorized(const Request& request) {
    const auto token = token_from(request);
    if (token.empty()) return false;
    std::lock_guard lock(mutex_);
    return sessions_.contains(token) || valid_record(directory_ / token);
}

void Pairing::connect(const Connection& connection, const Request& request) {
    const auto supplied = request.header("x-transfer-code");
    const bool remember = request.header("x-remember-device") == "1";
    std::string token;
    {
        std::lock_guard lock(mutex_);
        const auto now = Clock::now();
        if (now >= expires_) rotate_code(now);
        if (now < retry_after_) return respond(connection, "429 Too Many Requests", "Try again in 30 seconds");
        if (supplied != code_) {
            if (++failures_ >= 5) {
                retry_after_ = now + 30s;
                failures_ = 0;
            }
            return respond(connection, "401 Unauthorized", "Incorrect or expired pairing code");
        }
        token = random_key();
        if (remember) {
            std::size_t count = 0;
            for (const auto& entry : fs::directory_iterator(directory_)) {
                const auto name = entry.path().filename().string();
                if (name.size() != 32 || name.find_first_not_of("0123456789abcdef") != name.npos) continue;
                if (valid_record(entry.path())) ++count;
                else if (fs::is_regular_file(entry.symlink_status())) fs::remove(entry.path());
            }
            if (count >= max_devices) return respond(connection, "507 Insufficient Storage", "Remembered device limit reached");
            const DeviceRecord record{"1", std::string(device_platform(request.header("user-agent"))),
                                      std::to_string(std::time(nullptr)), random_key(), client_name(request)};
            if (!write_device(directory_ / token, record)) return respond(connection, "500 Internal Server Error", "Cannot save device authorization");
        } else {
            if (sessions_.size() >= max_devices) return respond(connection, "507 Insufficient Storage", "Session limit reached");
            sessions_.emplace(token, true);
        }
        failures_ = 0;
        rotate_code(now);
    }
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(trust_lifetime).count();
    respond(connection, "200 OK", "Connected", "text/plain; charset=utf-8",
            cookie_header(token, remember ? "; Max-Age=" + std::to_string(seconds) : ""));
}

void Pairing::preferences(const Connection& connection, const Request& request) {
    const auto token = token_from(request);
    const bool change = request.method == "POST";
    const auto value = request.header("x-auto-connect");
    if (change && value != "0" && value != "1") return respond(connection, "400 Bad Request", "Invalid preference");
    bool automatic = true;
    bool known = false;
    if (!token.empty()) {
        std::lock_guard lock(mutex_);
        if (const auto session = sessions_.find(token); session != sessions_.end()) {
            if (change) session->second = value == "1";
            automatic = session->second;
            known = true;
        } else if (const auto record = directory_ / token; valid_record(record)) {
            auto info = read_device(record);
            bool update = false;
            if (change) {
                info.preference = value;
                update = true;
            }
            if (!public_device_id(info.id)) { info.id = random_key(); update = true; }
            if (info.added.empty()) info.added = std::to_string(std::time(nullptr));
            if (info.platform.empty()) info.platform = device_platform(request.header("user-agent"));
            const auto name = client_name(request);
            if (info.name.empty() || (name != device_platform(request.header("user-agent")) && info.name != name)) {
                info.name = name;
                update = true;
            }
            if (update && !write_device(record, info)) return respond(connection, "500 Internal Server Error", "Cannot save preference");
            automatic = info.preference != "0";
            known = true;
        }
    }
    if (change && !known) return respond(connection, "401 Unauthorized", "Connect first");
    const std::string body = std::string("{\"known\":") + (known ? "true" : "false") +
                             ",\"automatic\":" + (automatic ? "true}" : "false}");
    respond(connection, "200 OK", body, "application/json; charset=utf-8");
}

void Pairing::history(const Connection& connection, const Request& request) {
    const auto current = token_from(request);
    std::string body = "[";
    {
        std::lock_guard lock(mutex_);
        for (const auto& entry : fs::directory_iterator(directory_)) {
            const auto token = entry.path().filename().string();
            if (token.size() != 32 || token.find_first_not_of("0123456789abcdef") != token.npos || !valid_record(entry.path())) continue;
            auto record = read_device(entry.path());
            constexpr std::array<std::string_view, 6> platforms{"Android", "Windows", "iOS", "macOS", "Linux", "Device"};
            if (std::find(platforms.begin(), platforms.end(), record.platform) == platforms.end()) record.platform = "Device";
            if (body.size() > 1) body += ',';
            body += "{\"platform\":\"" + record.platform + "\",\"name\":\"" + json_device_name(device_name(record.name, record.platform)) +
                    "\",\"added\":" + std::to_string(parse_number(record.added).value_or(0));
            body += token == current ? ",\"current\":true}" : ",\"current\":false}";
        }
    }
    respond(connection, "200 OK", body + ']', "application/json; charset=utf-8");
}

std::string Pairing::device_id(const Request& request) {
    const auto token = token_from(request);
    if (token.empty()) return {};
    std::lock_guard lock(mutex_);
    if (!valid_record(directory_ / token)) return {};
    auto id = read_device(directory_ / token).id;
    return public_device_id(id) ? std::move(id) : std::string{};
}

bool Pairing::has_device(std::string_view id) {
    std::lock_guard lock(mutex_);
    for (const auto& entry : fs::directory_iterator(directory_)) {
        if (public_device_id(entry.path().filename().string()) && valid_record(entry.path()) && read_device(entry.path()).id == id) return true;
    }
    return false;
}

void Pairing::update_devices() {
    std::lock_guard lock(mutex_);
    for (const auto& entry : fs::directory_iterator(directory_)) {
        if (!public_device_id(entry.path().filename().string()) || !valid_record(entry.path())) continue;
        auto record = read_device(entry.path());
        if (public_device_id(record.id)) continue;
        record.id = random_key();
        if (record.preference.empty()) record.preference = "1";
        if (record.platform.empty()) record.platform = "Device";
        if (record.name.empty()) record.name = record.platform;
        if (!write_device(entry.path(), record)) throw std::runtime_error("Cannot update a device record");
    }
}

void Pairing::forget(const Connection& connection, const Request& request) {
    if (request.header("x-forget-device") != "1") return respond(connection, "400 Bad Request", "Invalid request");
    if (const auto token = token_from(request); !token.empty()) {
        std::lock_guard lock(mutex_);
        sessions_.erase(token);
        fs::remove(directory_ / token);
    }
    respond(connection, "200 OK", "Forgotten", "text/plain; charset=utf-8", cookie_header("", "; Max-Age=0"));
}
