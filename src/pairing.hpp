#pragma once

#include "http.hpp"

#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>

std::string random_key();

class Pairing {
public:
    explicit Pairing(std::filesystem::path directory);
    void refresh_code();
    bool authorized(const Request& request);
    void connect(const Connection& connection, const Request& request);
    void forget(const Connection& connection, const Request& request);
    void preferences(const Connection& connection, const Request& request);
    void history(const Connection& connection, const Request& request);
    std::string device_id(const Request& request);
    bool has_device(std::string_view id);
    void update_devices();

private:
    using Clock = std::chrono::steady_clock;
    void rotate_code(Clock::time_point now);

    const std::filesystem::path directory_;
    std::mutex mutex_;
    std::string code_;
    Clock::time_point expires_{};
    Clock::time_point retry_after_{};
    int failures_ = 0;
    std::unordered_map<std::string, bool> sessions_;
};
