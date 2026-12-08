#include "http.hpp"
#include "page.hpp"
#include "pairing.hpp"
#include "thumbnail.hpp"
#include "identity.hpp"
#include "bridge.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {
#ifdef _WIN32
const std::string host_name = computer_name();
#else
const std::string host_name = [] {
    char hostname[256]{};
    return gethostname(hostname, sizeof hostname - 1) == 0 ? device_name(hostname, "电脑") : std::string("电脑");
}();
#endif
constexpr std::uint64_t max_upload = 64ULL * 1024 * 1024 * 1024;
constexpr int buffer_size = 256 * 1024;
constexpr auto json_type = "application/json; charset=utf-8";
constexpr char hex[] = "0123456789abcdef";
constexpr auto incoming_staging = ".near-transfer-staging";

bool hidden_staging(std::string_view name) {
    std::string folded(name);
    for (auto& character : folded) if (character >= 'A' && character <= 'Z') character += 'a' - 'A';
    return folded == incoming_staging || folded.starts_with(".near-copy-");
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::optional<std::string> decode_name(std::string_view encoded) {
    std::string name;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] != '%') {
            name += encoded[i];
            continue;
        }
        if (encoded.size() - i < 3) return {};
        const auto high = hex_value(encoded[i + 1]);
        const auto low = hex_value(encoded[i + 2]);
        if (high < 0 || low < 0) return {};
        name += static_cast<char>(high * 16 + low);
        i += 2;
    }
    return name;
}

bool valid_utf8(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        if (lead < 0x80) continue;
        if (lead < 0xc2 || lead > 0xf4) return false;
        const unsigned tail = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (tail > text.size() - i) return false;
        const auto second = static_cast<unsigned char>(text[i]);
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) return false;
        for (unsigned index = 0; index < tail; ++index) {
            if ((static_cast<unsigned char>(text[i++]) & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

bool valid_name(std::string_view name) {
    if (name.empty() || name.size() > 255 || name.front() == ' ' ||
        name.back() == ' ' || name.back() == '.' || !valid_utf8(name)) return false;
    for (const unsigned char ch : name) {
        if (ch < 32 || ch == 127 || std::string_view{"\\/:*?\"<>|"}.find(ch) != name.npos) return false;
    }
    std::string stem{name.substr(0, name.find('.'))};
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (char& ch : stem) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
        stem == "CONIN$" || stem == "CONOUT$") return false;
    if (stem.starts_with("COM") || stem.starts_with("LPT")) {
        const std::string_view suffix{stem.data() + 3, stem.size() - 3};
        if ((suffix.size() == 1 && suffix.front() >= '0' && suffix.front() <= '9') ||
            suffix == "\xc2\xb9" || suffix == "\xc2\xb2" || suffix == "\xc2\xb3") return false;
    }
    return true;
}

std::string attachment(std::string_view name) {
    std::string result = "Content-Disposition: attachment; filename*=UTF-8''";
    for (const unsigned char ch : name) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_') {
            result += static_cast<char>(ch);
        } else {
            result += '%';
            result += hex[ch >> 4];
            result += hex[ch & 15];
        }
    }
    return result + "\r\n";
}

fs::path utf8_path(std::string_view name) {
    return fs::path(std::u8string(name.begin(), name.end()));
}

std::optional<fs::path> shared_path(fs::path base, std::string_view encoded, bool folder) {
    const auto decoded = decode_name(encoded);
    if (!decoded || (decoded->empty() && !folder)) return {};
    if (decoded->empty()) return base;
    auto remaining = std::string_view(*decoded);
    for (;;) {
        const auto slash = remaining.find('/');
        const auto name = remaining.substr(0, slash);
        if (!valid_name(name) || hidden_staging(name)) return {};
        base /= utf8_path(name);
        std::error_code error;
        const auto info = fs::symlink_status(base, error);
        const bool last = slash == remaining.npos;
        if (error || (last && !folder ? !fs::is_regular_file(info) : !fs::is_directory(info))) return {};
        const auto resolved = fs::canonical(base, error);
        if (error || resolved != base) return {};
        if (last) return base;
        remaining.remove_prefix(slash + 1);
    }
}

struct MediaType { std::string_view mime, kind; };

MediaType media_type(const fs::path& path) {
    auto extension = path.extension().u8string();
    for (auto& c : extension) if (c >= u8'A' && c <= u8'Z') c += u8'a' - u8'A';
    if (extension == u8".png") return {"image/png", "image"};
    if (extension == u8".jpg" || extension == u8".jpeg") return {"image/jpeg", "image"};
    if (extension == u8".webp") return {"image/webp", "image"};
    if (extension == u8".gif") return {"image/gif", "image"};
    if (extension == u8".bmp") return {"image/bmp", "image"};
    if (extension == u8".mp4") return {"video/mp4", "video"};
    if (extension == u8".webm") return {"video/webm", "video"};
    if (extension == u8".mp3") return {"audio/mpeg", "audio"};
    if (extension == u8".wav") return {"audio/wav", "audio"};
    if (extension == u8".txt" || extension == u8".md" || extension == u8".csv" ||
        extension == u8".json" || extension == u8".log") return {"text/plain; charset=utf-8", "text"};
    return {"application/octet-stream", "file"};
}

struct ByteRange { std::uint64_t begin, end; };

std::optional<ByteRange> byte_range(std::string_view header, std::uint64_t length) {
    if (!header.starts_with("bytes=") || !length) return {};
    header.remove_prefix(6);
    const auto dash = header.find('-');
    if (dash == header.npos) return {};
    const auto tail = header.substr(dash + 1);
    if (dash == 0) {
        const auto suffix = parse_number(tail);
        if (!suffix || !*suffix) return {};
        return ByteRange{length - std::min(length, *suffix), length - 1};
    }
    const auto first = parse_number(header.substr(0, dash));
    const auto last = tail.empty() ? std::optional{length - 1} : parse_number(tail);
    if (!first || !last || *first >= length || *last < *first) return {};
    return ByteRange{*first, std::min(*last, length - 1)};
}

struct StagingFile {
    fs::path directory;
    explicit StagingFile(const fs::path& parent) : directory(parent / random_key()) {
        if (!fs::create_directory(directory)) throw std::runtime_error("Cannot create staging directory");
    }
    ~StagingFile() {
        std::error_code ignored;
        fs::remove(directory / "payload", ignored);
        fs::remove(directory, ignored);
    }
};

std::error_code publish(const fs::path& staged, const fs::path& destination) {
#ifdef _WIN32
    if (MoveFileW(staged.c_str(), destination.c_str())) return {};
    const auto error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) return std::make_error_code(std::errc::file_exists);
    return {static_cast<int>(error), std::system_category()};
#else
    std::error_code error;
    fs::create_hard_link(staged, destination, error);
    return error;
#endif
}

class Transfer {
public:
    explicit Transfer(fs::path root, fs::path inbox, fs::path share, std::string admin, bool share_write)
        : root_(fs::absolute(root)), pairing_(root_ / "devices"), bridge_(root_ / "staging"), admin_(std::move(admin)),
          share_write_(share_write && !share.empty()) {
        fs::create_directories(root_);
        for (const auto* directory : {"inbox", "outbox", "staging", "devices", "deliveries"}) {
            const auto path = root_ / directory;
            fs::create_directory(path);
            if (!fs::is_directory(fs::symlink_status(path)) || fs::canonical(path) != fs::canonical(root_) / directory) {
                throw std::runtime_error("Data folders must be regular directories under the data root");
            }
        }
        inbox_ = inbox.empty() ? fs::canonical(root_ / "inbox") : approved_folder(inbox);
        shared_ = share.empty() ? fs::canonical(root_ / "outbox") : approved_folder(share);
        staging_ = inbox.empty() ? root_ / "staging" : inbox_ / incoming_staging;
        if (!inbox.empty()) {
            fs::create_directory(staging_);
            if (!fs::is_directory(fs::symlink_status(staging_)) || fs::canonical(staging_) != staging_) {
                throw std::runtime_error("Invalid staging directory in the selected inbox");
            }
        }
        if (share_write_) {
            fs::create_directory(shared_ / incoming_staging);
            if (fs::canonical(shared_ / incoming_staging) != shared_ / incoming_staging) {
                throw std::runtime_error("Invalid staging directory in the shared folder");
            }
        }
        pairing_.update_devices();
    }

    void refresh_code() { pairing_.refresh_code(); }

    void handle(const Connection& connection, const Request& request) {
        const auto& path = request.target;
        const auto length = request.length.value_or(0);
        if (path.starts_with("/api/desktop/")) {
            const auto id = request.header("x-paired-device");
            if (admin_.empty() || request.header("x-desktop-key") != admin_ || !public_device_id(id) || !pairing_.has_device(id)) {
                return respond(connection, "403 Forbidden", "Desktop authorization required");
            }
            return bridge_.desktop(connection, request, id);
        }
        if (path.starts_with("/api/mobile/")) {
            const auto id = pairing_.device_id(request);
            if (id.empty()) return respond(connection, "401 Unauthorized", "Remember this device first");
            return bridge_.mobile(connection, request, id);
        }
        if (path == "/api/upload" && request.method == "POST") {
            if (!pairing_.authorized(request)) return respond(connection, "401 Unauthorized", "Connect first");
            return upload(connection, request);
        }
        if (path == "/api/clipboard" && request.method == "POST") {
            if (!pairing_.authorized(request)) return respond(connection, "401 Unauthorized", "Connect first");
            return set_clipboard(connection, request);
        }
        if (length != 0 || request.headers.contains("expect")) {
            return respond(connection, "400 Bad Request", "Unexpected request body");
        }
        if (request.method == "GET" && path == "/") {
            return respond(connection, "200 OK", page, "text/html; charset=utf-8");
        }
        if (request.method == "GET" && path == "/api/host") {
            return respond(connection, "200 OK", host_name, "text/plain; charset=utf-8", "X-Near-Transfer: 2\r\n");
        }
        if (path == "/api/preferences" && (request.method == "GET" || request.method == "POST")) {
            return pairing_.preferences(connection, request);
        }
        if (request.method == "POST") {
            if (path == "/api/pair") return pairing_.connect(connection, request);
            if (path == "/api/forget") return pairing_.forget(connection, request);
        }
        if (!pairing_.authorized(request)) return respond(connection, "401 Unauthorized", "Connect first");
        if (request.method != "GET") return respond(connection, "404 Not Found", "Not found");
        if (path == "/api/devices") return pairing_.history(connection, request);
        if (path == "/api/clipboard") {
            std::string value;
            { std::lock_guard lock(clipboard_mutex_); value = clipboard_; }
            return respond(connection, "200 OK", value);
        }
        if (path == "/api/files") return list(connection);
        const auto root = fs::canonical(root_);
        for (const auto* directory : {"inbox", "outbox", "computer", "personal"}) {
            const std::string browse = std::string("/api/browse/") + directory + "?path=";
            const bool personal = std::string_view(directory) == "personal";
            const auto id = personal ? pairing_.device_id(request) : std::string{};
            const auto expected = personal ? root / "deliveries" / id : std::string_view(directory) == "computer" ? shared_ : root / directory;
            std::error_code error;
            const auto base = fs::canonical(expected, error);
            if (personal && (id.empty() || error) && path == browse) return respond(connection, "200 OK", "[]", json_type);
            if (error || base != expected || (personal && id.empty())) continue;
            if (path.starts_with(browse)) {
                const auto selected = shared_path(base, std::string_view(path).substr(browse.size()), true);
                if (!selected) return respond(connection, "404 Not Found", "Folder unavailable");
                return respond(connection, "200 OK", files(*selected), json_type);
            }
            for (const auto* operation : {"download", "preview", "thumbnail"}) {
                const std::string prefix = std::string("/api/") + operation + '/' + directory + "?name=";
                if (path.starts_with(prefix)) {
                    const auto selected = shared_path(base, std::string_view(path).substr(prefix.size()), false);
                    if (!selected) return respond(connection, "400 Bad Request", "File unavailable");
                    if (std::string_view(operation) == "thumbnail") {
                        if (media_type(*selected).kind == "image") {
                            if (const auto image = thumbnail(*selected)) return respond(connection, "200 OK", *image, "image/bmp");
                        }
                        return respond(connection, "415 Unsupported Media Type", "Thumbnail unavailable");
                    }
                    return download(connection, request, *selected, std::string_view(operation) == "preview");
                }
            }
        }
        respond(connection, "404 Not Found", "Not found");
    }

private:
    fs::path approved_folder(const fs::path& selected) const {
        const auto path = fs::canonical(selected);
        if (!fs::is_directory(path)) throw std::runtime_error("Selected path must be an existing directory");
        const auto root = fs::canonical(root_);
        const auto contains = [](const fs::path& base, const fs::path& child) {
            const auto rel = child.lexically_relative(base);
            return !rel.empty() && *rel.begin() != "..";
        };
        for (const auto* name : {"devices", "staging", "deliveries"}) {
            const auto internal = root / name;
            if (contains(path, internal) || contains(internal, path)) throw std::runtime_error("Selected folder overlaps private application data");
        }
        return path;
    }

    void set_clipboard(const Connection& connection, const Request& request) {
        if (!request.length || *request.length > 32 * 1024 || request.header("x-share-clipboard") != "1" ||
            request.headers.contains("expect")) return respond(connection, "400 Bad Request", "Invalid clipboard request");
        std::string value = request.initial_body;
        char buffer[4096];
        while (value.size() < *request.length) {
            const auto count = connection.receive(buffer, static_cast<int>(std::min<std::uint64_t>(sizeof buffer, *request.length - value.size())));
            if (count <= 0) return respond(connection, "400 Bad Request", "Incomplete clipboard text");
            value.append(buffer, count);
        }
        if (!valid_utf8(value) || value.find('\0') != value.npos) return respond(connection, "400 Bad Request", "UTF-8 text required");
        { std::lock_guard lock(clipboard_mutex_); clipboard_ = std::move(value); }
        respond(connection, "200 OK", "Shared");
    }

    void upload(const Connection& connection, const Request& request) const {
        const auto name = decode_name(request.header("x-file-name"));
        if (!name || !valid_name(*name) || hidden_staging(*name) || request.header("content-type") != "application/octet-stream") {
            return respond(connection, "400 Bad Request", "Invalid file name or content type");
        }
        if (!request.length) return respond(connection, "411 Length Required", "File size required");
        const auto size = *request.length;
        if (size > max_upload) return respond(connection, "413 Content Too Large", "File exceeds 64 GiB");
        if (request.headers.contains("expect") && request.header("expect") != "100-continue") {
            return respond(connection, "417 Expectation Failed", "Unsupported expectation");
        }
        auto target = inbox_;
        auto staging = staging_;
        if (request.headers.contains("x-target-folder")) {
            if (!share_write_) return respond(connection, "403 Forbidden", "Computer folder is read-only");
            if (fs::canonical(shared_) != shared_) return respond(connection, "503 Service Unavailable", "Shared folder has changed");
            const auto selected = shared_path(shared_, request.header("x-target-folder"), true);
            if (!selected) return respond(connection, "404 Not Found", "Target folder unavailable");
            target = *selected;
            staging = shared_ / incoming_staging;
        }
        if (fs::canonical(target) != target || fs::canonical(staging) != fs::canonical(staging.parent_path()) / staging.filename()) {
            return respond(connection, "503 Service Unavailable", "Receive folder has changed");
        }
        const auto destination = target / utf8_path(*name);
        if (fs::symlink_status(destination).type() != fs::file_type::not_found) {
            return respond(connection, "409 Conflict", "A file with that name already exists");
        }
        if (size > fs::space(staging).available) {
            return respond(connection, "507 Insufficient Storage", "Not enough disk space");
        }
        StagingFile stage(staging);
        const auto temporary = stage.directory / "payload";
        std::ofstream output(temporary, std::ios::binary);
        if (!output) return respond(connection, "507 Insufficient Storage", "Cannot open a temporary file");
        if (request.header("expect") == "100-continue" && !connection.send("HTTP/1.1 100 Continue\r\n\r\n")) return;

        output.write(request.initial_body.data(), request.initial_body.size());
        auto remaining = size - request.initial_body.size();
        std::array<char, buffer_size> buffer;
        while (remaining > 0 && output) {
            const auto count = connection.receive(buffer.data(), static_cast<int>(std::min<std::uint64_t>(buffer.size(), remaining)));
            if (count <= 0) return respond(connection, "400 Bad Request", "Incomplete upload");
            output.write(buffer.data(), count);
            remaining -= count;
        }
        output.close();
        if (!output) return respond(connection, "507 Insufficient Storage", "Cannot write the file");
        if (const auto error = publish(temporary, destination)) {
            if (error == std::errc::file_exists) return respond(connection, "409 Conflict", "A file with that name already exists");
            return respond(connection, "500 Internal Server Error", "Cannot save the file");
        }
        respond(connection, "201 Created", "Saved");
    }

    void list(const Connection& connection) const {
        const auto root = fs::canonical(root_);
        const auto list_root = [&](const char* directory) {
            std::error_code error;
            const auto path = root / directory;
            return fs::canonical(path, error) == path && !error ? files(path) : std::string("[]");
        };
        respond(connection, "200 OK", "{\"inbox\":" + list_root("inbox") +
                ",\"outbox\":" + list_root("outbox") + '}', json_type);
    }

    std::string files(const fs::path& path) const {
        std::string body = "[";
        int count = 0;
        for (const auto& entry : fs::directory_iterator(path)) {
            std::error_code error;
            const auto info = entry.symlink_status(error);
            const bool folder = fs::is_directory(info);
            if (error || (!folder && !fs::is_regular_file(info))) continue;
            const auto utf8 = entry.path().filename().u8string();
            const std::string name(utf8.begin(), utf8.end());
            if (!valid_name(name) || hidden_staging(name)) continue;
            const auto size = folder ? 0 : entry.file_size(error);
            if (error) continue;
            if (count++ > 0) body += ',';
            body += "{\"name\":\"" + name + "\",\"size\":" + std::to_string(size) + ",\"kind\":\"";
            body += folder ? "folder" : media_type(entry.path()).kind;
            body += '"';
            const auto changed = entry.last_write_time(error);
            if (!error) body += ",\"revision\":\"" + std::to_string(changed.time_since_epoch().count()) + '"';
            body += '}';
            if (count >= 1000) break;
        }
        return body + ']';
    }

    void download(const Connection& connection, const Request& request, const fs::path& path, bool preview) const {
        const auto type = media_type(path);
        if (preview && type.kind == "file") return respond(connection, "415 Unsupported Media Type", "Preview unavailable");
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        const auto end = input.tellg();
        if (end < 0) return respond(connection, "404 Not Found", "File unavailable");
        const auto size = static_cast<std::uint64_t>(end);
        const auto name = path.filename().u8string();
        std::string headers = "Accept-Ranges: bytes\r\n";
        if (!preview) headers += attachment(std::string(name.begin(), name.end()));
        auto remaining = (preview && type.kind == "text") ? std::min<std::uint64_t>(size, 128 * 1024) : size;
        const auto range = request.header("range");
        std::string_view status = "200 OK";
        auto start = std::uint64_t{0};
        if (!range.empty() && !request.headers.contains("if-range") && range.find(',') == range.npos) {
            const auto parts = byte_range(range, remaining);
            const auto total = std::to_string(remaining);
            if (!parts) return respond(connection, "416 Range Not Satisfiable", "Invalid byte range",
                                       "text/plain; charset=utf-8", "Content-Range: bytes */" + total + "\r\n");
            start = parts->begin;
            remaining = parts->end - start + 1;
            status = "206 Partial Content";
            headers += "Content-Range: bytes " + std::to_string(start) + '-' + std::to_string(parts->end) + '/' + total + "\r\n";
        }
        if (!input.seekg(static_cast<std::streamoff>(start))) return respond(connection, "404 Not Found", "File unavailable");
        if (!send_headers(connection, status, preview ? type.mime : "application/octet-stream", remaining, headers)) return;
        std::array<char, buffer_size> buffer;
        while (remaining > 0 && input.read(buffer.data(), std::min<std::uint64_t>(buffer.size(), remaining))) {
            if (!connection.send({buffer.data(), static_cast<std::size_t>(input.gcount())})) return;
            remaining -= input.gcount();
        }
    }

    fs::path root_;
    Pairing pairing_;
    DeviceBridge bridge_;
    std::string admin_;
    bool share_write_;
    fs::path inbox_, shared_, staging_;
    std::mutex clipboard_mutex_;
    std::string clipboard_;
};

[[noreturn]] void serve(Socket listener, Transfer& transfer, std::uint16_t port) {
    while (true) {
        const auto socket = accept(listener, nullptr, nullptr);
        if (socket == invalid_socket) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        const Connection connection(socket);
        try {
            if (const auto request = read_request(connection, port)) transfer.handle(connection, *request);
            else respond(connection, "400 Bad Request", "Invalid HTTP request");
        } catch (const std::exception& error) {
            std::cerr << "Request failed: " << error.what() << '\n';
            respond(connection, "500 Internal Server Error", "Transfer failed on the host");
        }
        connection.finish();
    }
}

void background_services(Transfer& transfer, in_addr address, std::uint16_t port) {
    sockaddr_in group{};
    group.sin_family = AF_INET;
    group.sin_port = htons(47656);
    inet_pton(AF_INET, "239.255.77.77", &group.sin_addr);
    auto broadcast = group;
    broadcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    const auto ip = ntohl(address.s_addr);
    // A loopback-only host (including USB reverse) must never advertise to the LAN.
    const bool advertise = ip != 0 && (ip >> 24) != 127;
    const auto sender = advertise ? socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) : invalid_socket;
    const int ttl = 1;
    sockaddr_in source{};
    source.sin_family = AF_INET;
    source.sin_addr = address;
    const bool bound = sender != invalid_socket && bind(sender, reinterpret_cast<const sockaddr*>(&source), sizeof source) == 0;
    const bool can_announce = bound &&
        setsockopt(sender, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&address), sizeof address) == 0 &&
        setsockopt(sender, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof ttl) == 0;
    const int enabled = 1;
    const bool can_broadcast = bound && setsockopt(sender, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&enabled), sizeof enabled) == 0;
    const auto announcement = "NEAR-TRANSFER/2 " + std::to_string(port) + " " + host_name;
    for (;;) {
        if (can_announce) {
            sendto(sender, announcement.data(), static_cast<int>(announcement.size()), 0,
                   reinterpret_cast<const sockaddr*>(&group), sizeof group);
        }
        if (can_broadcast) {
            sendto(sender, announcement.data(), static_cast<int>(announcement.size()), 0,
                   reinterpret_cast<const sockaddr*>(&broadcast), sizeof broadcast);
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
        try { transfer.refresh_code(); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; }
    }
}
}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        std::string address = "127.0.0.1";
        std::uint16_t port = 8765;
        fs::path root = "data";
        fs::path inbox, share;
        std::string admin;
        bool share_write = false;
        for (int i = 1; i < argc; ++i) {
            const auto option = fs::path(argv[i]).string();
            if (option == "--help") {
                std::cout << "lan-transfer [--listen IPv4] [--port 0-65535] [--root directory] [--inbox directory] [--share directory]\n";
                return 0;
            }
            if (i + 1 == argc) throw std::runtime_error("Missing value for " + option);
            const fs::path value(argv[++i]);
            if (option == "--listen") address = value.string();
            else if (option == "--root") root = value;
            else if (option == "--inbox") inbox = value;
            else if (option == "--share") share = value;
            else if (option == "--share-write") share_write = value == "1";
            else if (option == "--desktop-key" && public_device_id(value.string())) admin = value.string();
            else if (option == "--port") {
                const auto parsed = parse_number(value.string());
                if (!parsed || *parsed > 65535) throw std::runtime_error("Invalid port");
                port = static_cast<std::uint16_t>(*parsed);
            } else throw std::runtime_error("Unknown option: " + option);
        }

#ifdef _WIN32
        WSADATA winsock{};
        if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) throw std::runtime_error("Cannot initialize Winsock");
#else
        std::signal(SIGPIPE, SIG_IGN);
#endif
        sockaddr_in endpoint{};
        endpoint.sin_family = AF_INET;
        endpoint.sin_port = htons(port);
        if (inet_pton(AF_INET, address.c_str(), &endpoint.sin_addr) != 1) throw std::runtime_error("Invalid IPv4 address");
        const auto listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == invalid_socket) throw std::runtime_error("Cannot create listener");
        const Connection listener_owner(listener);
#ifdef _WIN32
        const int exclusive = 1;
        if (setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof exclusive) != 0) {
            throw std::runtime_error("Cannot configure the listener");
        }
#endif
        if (bind(listener, reinterpret_cast<const sockaddr*>(&endpoint), sizeof endpoint) != 0 || listen(listener, 16) != 0) {
            throw std::runtime_error("Cannot listen on that address and port");
        }
#ifdef _WIN32
        int endpoint_length = sizeof endpoint;
#else
        socklen_t endpoint_length = sizeof endpoint;
#endif
        if (getsockname(listener, reinterpret_cast<sockaddr*>(&endpoint), &endpoint_length) != 0) {
            throw std::runtime_error("Cannot read the listening port");
        }
        port = ntohs(endpoint.sin_port);
        Transfer transfer(root, inbox, share, std::move(admin), share_write);
        const auto browser_address = address == "0.0.0.0" ? "127.0.0.1" : address;
        std::cout << "Open http://" << browser_address << ':' << port << "/\n";
        transfer.refresh_code();
        if (address == "0.0.0.0") std::cout << "On Android, use the Windows IPv4 address and this port.\n";
        std::cout << "Ctrl+C stops the service.\n" << std::flush;
        std::vector<std::thread> workers;
        workers.reserve(7);
        try {
            std::thread(background_services, std::ref(transfer), endpoint.sin_addr, port).detach();
            for (int i = 0; i < 7; ++i) workers.emplace_back(serve, listener, std::ref(transfer), port);
        } catch (...) {
            // Keep serving with the workers already started if thread creation fails.
        }
        serve(listener, transfer, port);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
