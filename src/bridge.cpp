#include "bridge.hpp"

#include "identity.hpp"
#include "pairing.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
constexpr auto max_file = 64ULL * 1024 * 1024 * 1024;
constexpr auto max_clip_file = 128ULL * 1024 * 1024;

bool copy_body(const Connection& connection, const Request& request, std::ostream& output) {
    if (!request.length || request.headers.contains("expect")) return false;
    output.write(request.initial_body.data(), request.initial_body.size());
    std::array<char, 128 * 1024> buffer;
    auto left = *request.length - request.initial_body.size();
    while (left && output) {
        const auto count = connection.receive(buffer.data(), static_cast<int>(std::min<std::uint64_t>(buffer.size(), left)));
        if (count <= 0) return false;
        output.write(buffer.data(), count);
        left -= count;
    }
    output.flush();
    return !!output;
}

void stream_file(const Connection& connection, const fs::path& path, std::string_view headers = {}) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size < 0 || !input.seekg(0)) return respond(connection, "404 Not Found", "File unavailable");
    if (!send_headers(connection, "200 OK", "application/octet-stream", static_cast<std::uint64_t>(size), headers)) return;
    std::array<char, 256 * 1024> buffer;
    while (input.read(buffer.data(), buffer.size()) || input.gcount()) {
        if (!connection.send({buffer.data(), static_cast<std::size_t>(input.gcount())})) return;
    }
}
}  // namespace

DeviceBridge::Payload::~Payload() {
    if (path.empty()) return;
    std::error_code ignored;
    fs::remove(path, ignored);
}

std::shared_ptr<DeviceBridge::Payload> DeviceBridge::receive_payload(const Connection& connection, const Request& request, std::uint64_t limit) {
    const auto name = request.header("x-mobile-name");
    if (name.empty() || name.size() > 765 || name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz%._-!'()*~") != name.npos ||
        !request.length || *request.length > limit || request.headers.contains("expect") || *request.length > fs::space(staging_).available) return {};
    auto file = std::make_shared<Payload>();
    file->name = name;
    file->path = staging_ / ("payload-" + random_key());
    std::ofstream output(file->path, std::ios::binary);
    if (!output || !copy_body(connection, request, output)) return {};
    output.close();
    return output ? file : nullptr;
}

DeviceBridge::Job::~Job() {
    if (result.empty()) return;
    std::error_code ignored;
    fs::remove(result, ignored);
}

void DeviceBridge::cleanup() {
    const auto now = Clock::now();
    std::erase_if(jobs_, [&](const auto& entry) {
        const auto& job = entry.second;
        const auto lifetime = job->assigned && job->input && !job->complete ? 15min : 2min;
        return !job->busy && now - job->touched > lifetime;
    });
    std::erase_if(devices_, [&](const auto& entry) { return now - entry.second.seen > 30min; });
    for (auto& [_, device] : devices_) if (device.file && now - device.file->created > 15min) device.file.reset();
}

void DeviceBridge::desktop(const Connection& connection, const Request& request, std::string_view device) {
    const auto target = std::string_view(request.target).substr(13);
    if (target == "clipboard") return clipboard(connection, request, device, false);
    if (target == "file-clipboard") return file_clipboard(connection, request, device, false);
    if (target == "import" && request.method == "POST") return import(connection, request, device);
    if (target == "available" && request.method == "GET") {
        bool available;
        {
            std::lock_guard lock(mutex_);
            const auto found = devices_.find(device);
            available = found != devices_.end() && found->second.sharing && Clock::now() - found->second.seen < 8s;
        }
        return respond(connection, available ? "200 OK" : "404 Not Found", available ? "Online" : "Folder unavailable");
    }
    if (target == "job" && request.method == "POST" && request.length.value_or(0) == 0) {
        const auto op = request.header("x-mobile-operation");
        const auto entry = request.header("x-mobile-entry");
        if ((op != "file" && op != "list") || (!public_device_id(entry) && !(entry == "root" && op == "list"))) {
            return respond(connection, "400 Bad Request", "Invalid operation");
        }
        std::string result;
        {
            std::lock_guard lock(mutex_);
            cleanup();
            const auto found = devices_.find(device);
            if (found == devices_.end() || !found->second.sharing || Clock::now() - found->second.seen > 8s) {
                return respond(connection, "503 Service Unavailable", "Phone folder is unavailable");
            }
            if (jobs_.size() >= 32) return respond(connection, "429 Too Many Requests", "Too many requests");
            auto job = std::make_shared<Job>();
            job->id = random_key();
            job->device = device;
            job->op = op;
            job->entry = entry;
            job->touched = Clock::now();
            result = job->id;
            jobs_.emplace(result, job);
        }
        return respond(connection, "200 OK", result);
    }
    if (target == "result" && request.method == "GET") {
        std::shared_ptr<Job> job;
        {
            std::lock_guard lock(mutex_);
            const auto found = jobs_.find(request.header("x-mobile-job"));
            if (found == jobs_.end() || found->second->device != device) return respond(connection, "404 Not Found", "Request expired");
            if (!found->second->complete) return respond(connection, "202 Accepted", "Waiting");
            job = found->second;
            jobs_.erase(found);
        }
        if (job->failed) return respond(connection, "409 Conflict", "Phone file unavailable");
        if (job->input) return respond(connection, "200 OK", "Imported");
        return stream_file(connection, job->result);
    }
    respond(connection, "404 Not Found", "Unknown request");
}

void DeviceBridge::import(const Connection& connection, const Request& request, std::string_view device) {
    const auto entry = request.header("x-mobile-entry");
    if (entry != "root" && !public_device_id(entry)) return respond(connection, "400 Bad Request", "Invalid destination");
    {
        std::lock_guard lock(mutex_);
        cleanup();
        const auto peer = devices_.find(device);
        if (peer == devices_.end() || !peer->second.writable || Clock::now() - peer->second.seen > 8s) {
            return respond(connection, "503 Service Unavailable", "Phone has no writable directory");
        }
        if (jobs_.size() >= 32) return respond(connection, "429 Too Many Requests", "Queue is full");
    }
    auto input = receive_payload(connection, request, max_file);
    if (!input) return respond(connection, "400 Bad Request", "File upload incomplete or too large");
    auto job = std::make_shared<Job>();
    job->id = random_key();
    job->device = device;
    job->op = "put";
    job->entry = entry;
    job->input = std::move(input);
    job->touched = Clock::now();
    {
        std::lock_guard lock(mutex_);
        if (jobs_.size() >= 32) return respond(connection, "429 Too Many Requests", "Queue is full");
        jobs_.emplace(job->id, job);
    }
    respond(connection, "200 OK", job->id);
}

void DeviceBridge::mobile(const Connection& connection, const Request& request, std::string_view device) {
    const auto target = std::string_view(request.target).substr(12);
    if (target == "clipboard") return clipboard(connection, request, device, true);
    if (target == "file-clipboard") return file_clipboard(connection, request, device, true);
    if (target == "reply" && request.method == "POST") return reply(connection, request, device);
    if (target == "payload" && request.method == "GET") {
        std::shared_ptr<Payload> input;
        {
            std::lock_guard lock(mutex_);
            const auto job = jobs_.find(request.header("x-mobile-job"));
            if (job != jobs_.end() && job->second->device == device && job->second->assigned && !job->second->complete) {
                input = job->second->input;
                job->second->touched = Clock::now();
            }
        }
        if (!input) return respond(connection, "404 Not Found", "File unavailable");
        return stream_file(connection, input->path, "X-Mobile-Name: " + input->name + "\r\n");
    }
    if (target == "next" && request.method == "GET") {
        std::string task;
        {
            std::lock_guard lock(mutex_);
            cleanup();
            auto& peer = devices_[std::string(device)];
            peer.seen = Clock::now();
            peer.sharing = request.header("x-mobile-browse") == "1";
            peer.writable = peer.sharing && request.header("x-mobile-write") == "1";
            peer.sync = request.header("x-mobile-clipboard") == "1";
            if (!peer.sync) { peer.clipboard.clear(); peer.has_clipboard = false; peer.file.reset(); }
            for (auto& [_, job] : jobs_) {
                if (job->device == device && (job->input ? peer.writable : peer.sharing) && !job->assigned) {
                    job->assigned = true;
                    task = job->id + ' ' + job->op + ' ' + job->entry;
                    break;
                }
            }
        }
        return respond(connection, "200 OK", task);
    }
    respond(connection, "404 Not Found", "Unknown request");
}

void DeviceBridge::reply(const Connection& connection, const Request& request, std::string_view id) {
    std::shared_ptr<Job> job;
    {
        std::lock_guard lock(mutex_);
        const auto found = jobs_.find(request.header("x-mobile-job"));
        if (found == jobs_.end() || found->second->device != id || !found->second->assigned ||
            found->second->busy || found->second->complete) return respond(connection, "404 Not Found", "Unknown request");
        job = found->second;
        job->busy = true;
    }
    bool saved = false;
    if (job->input) saved = request.header("x-mobile-failed") != "1" && request.length.value_or(0) == 0;
    else if (request.header("x-mobile-failed") != "1" && request.length &&
        *request.length <= (job->op == "list" ? 512 * 1024 : max_file)) {
        job->result = staging_ / ("bridge-" + job->id);
        std::ofstream result(job->result, std::ios::binary);
        saved = result && copy_body(connection, request, result);
        result.close();
        saved = saved && !!result;
    }
    {
        std::lock_guard lock(mutex_);
        job->busy = false;
        job->complete = true;
        job->failed = !saved;
        job->touched = Clock::now();
    }
    respond(connection, "200 OK", "Received");
}

void DeviceBridge::file_clipboard(const Connection& connection, const Request& request, std::string_view id, bool phone) {
    if (request.method == "POST") {
        {
            std::lock_guard lock(mutex_);
            const auto peer = devices_.find(id);
            if (peer == devices_.end() || !peer->second.sync || Clock::now() - peer->second.seen > 8s) {
                return respond(connection, "503 Service Unavailable", "File clipboard is disabled");
            }
        }
        auto value = receive_payload(connection, request, max_clip_file);
        if (!value) return respond(connection, "400 Bad Request", "Clipboard file is unavailable or too large");
        {
            std::lock_guard lock(mutex_);
            const auto peer = devices_.find(id);
            if (peer == devices_.end() || !peer->second.sync) return respond(connection, "503 Service Unavailable", "File clipboard is disabled");
            peer->second.file = std::move(value);
            peer->second.clipboard.clear();
            peer->second.has_clipboard = false;
            peer->second.from_phone = phone;
            ++peer->second.revision;
        }
        return respond(connection, "200 OK", "Shared");
    }
    if (request.method == "GET") {
        std::shared_ptr<Payload> file;
        std::uint64_t revision = 0;
        {
            std::lock_guard lock(mutex_);
            const auto peer = devices_.find(id);
            if (peer != devices_.end() && peer->second.sync && Clock::now() - peer->second.seen < 8s &&
                peer->second.from_phone != phone && peer->second.file && Clock::now() - peer->second.file->created < 15min) {
                revision = peer->second.revision;
                file = peer->second.file;
            }
        }
        if (file && parse_number(request.header("x-clipboard-revision")) != revision) {
            return stream_file(connection, file->path, "X-Mobile-Name: " + file->name + "\r\nX-Clipboard-Revision: " + std::to_string(revision) + "\r\n");
        }
        return respond(connection, "204 No Content", "");
    }
    respond(connection, "405 Method Not Allowed", "Invalid method");
}

void DeviceBridge::clipboard(const Connection& connection, const Request& request, std::string_view id, bool phone) {
    if (request.method == "POST") {
        if (!request.length || *request.length > 32 * 1024 || request.header("x-sync-text") != "1") {
            return respond(connection, "400 Bad Request", "Invalid clipboard update");
        }
        std::ostringstream buffer;
        if (!copy_body(connection, request, buffer)) return respond(connection, "400 Bad Request", "Incomplete clipboard");
        auto text = buffer.str();
        if (text.find('\0') != text.npos) return respond(connection, "400 Bad Request", "Invalid clipboard text");
        {
            std::lock_guard lock(mutex_);
            auto& device = devices_[std::string(id)];
            if (!device.sync || Clock::now() - device.seen > 8s) return respond(connection, "503 Service Unavailable", "Clipboard is unavailable");
            if (!device.has_clipboard || device.clipboard != text) {
                device.file.reset();
                device.clipboard = std::move(text);
                device.has_clipboard = true;
                device.from_phone = phone;
                ++device.revision;
            }
        }
        return respond(connection, "200 OK", "Updated");
    }
    if (request.method == "GET") {
        std::string text;
        std::uint64_t revision = 0;
        bool remote = false;
        {
            std::lock_guard lock(mutex_);
            const auto found = devices_.find(id);
            if (found != devices_.end() && found->second.sync && Clock::now() - found->second.seen < 8s) {
                revision = found->second.revision;
                remote = found->second.has_clipboard && found->second.from_phone != phone;
                if (remote) text = found->second.clipboard;
            }
        }
        const std::string info = "X-Clipboard-Revision: " + std::to_string(revision) + "\r\n";
        if (remote && parse_number(request.header("x-clipboard-revision")) != revision) {
            return respond(connection, "200 OK", text, "text/plain; charset=utf-8", info);
        }
        return respond(connection, "204 No Content", "", "text/plain; charset=utf-8", info);
    }
    respond(connection, "405 Method Not Allowed", "Invalid method");
}
