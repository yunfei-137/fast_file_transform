#pragma once

#include "http.hpp"

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>

class DeviceBridge {
public:
    explicit DeviceBridge(std::filesystem::path staging) : staging_(std::move(staging)) {}
    void desktop(const Connection&, const Request&, std::string_view id);
    void mobile(const Connection&, const Request&, std::string_view id);

private:
    using Clock = std::chrono::steady_clock;
    struct Payload {
        ~Payload();
        std::filesystem::path path;
        std::string name;
        Clock::time_point created = Clock::now();
    };
    struct Job {
        ~Job();
        std::string id, device, op, entry;
        std::filesystem::path result;
        std::shared_ptr<Payload> input;
        Clock::time_point touched;
        bool assigned = false, busy = false, complete = false, failed = false;
    };
    struct Device {
        Clock::time_point seen{};
        bool sharing = false;
        bool writable = false;
        bool sync = false;
        bool has_clipboard = false;
        std::string clipboard;
        std::uint64_t revision = 0;
        bool from_phone = false;
        std::shared_ptr<Payload> file;
    };
    void cleanup();
    void clipboard(const Connection&, const Request&, std::string_view device, bool phone);
    void file_clipboard(const Connection&, const Request&, std::string_view device, bool phone);
    void import(const Connection&, const Request&, std::string_view device);
    std::shared_ptr<Payload> receive_payload(const Connection&, const Request&, std::uint64_t limit);
    void reply(const Connection&, const Request&, std::string_view id);
    const std::filesystem::path staging_;
    std::mutex mutex_;
    std::map<std::string, std::shared_ptr<Job>, std::less<>> jobs_;
    std::map<std::string, Device, std::less<>> devices_;
};
