#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#endif

inline bool public_device_id(std::string_view value) {
    return value.size() == 32 && value.find_first_not_of("0123456789abcdef") == value.npos;
}

inline std::string device_name(std::string_view value, std::string_view fallback) {
    if (value.empty() || value.size() > 120) return std::string(fallback);
    for (std::size_t index = 0; index < value.size();) {
        auto first = static_cast<unsigned char>(value[index++]);
        if (first < 32 || first == 127) return std::string(fallback);
        if (first < 128) continue;
        if (first < 0xc2 || first > 0xf4) return std::string(fallback);
        const unsigned tail = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        if (tail > value.size() - index) return std::string(fallback);
        const auto second = static_cast<unsigned char>(value[index]);
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) return std::string(fallback);
        for (unsigned rest = 0; rest < tail; ++rest) {
            if ((static_cast<unsigned char>(value[index++]) & 0xc0) != 0x80) return std::string(fallback);
        }
    }
    return std::string(value);
}

inline std::string json_device_name(std::string_view value) {
    std::string escaped;
    for (char character : value) {
        if (character == '"' || character == '\\') escaped += '\\';
        escaped += character;
    }
    return escaped;
}

struct DeviceRecord {
    std::string preference, platform, added, id, name;
};

inline DeviceRecord read_device(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    DeviceRecord record;
    std::getline(file, record.preference);
    std::getline(file, record.platform);
    std::getline(file, record.added);
    std::getline(file, record.id);
    std::getline(file, record.name);
    return record;
}

#ifdef _WIN32
inline std::string utf8_name(std::wstring_view name) {
    const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0, nullptr, nullptr);
    std::string result(length, '\0');
    if (length) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), result.data(), length, nullptr, nullptr);
    return result;
}

inline std::string computer_name() {
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD size = static_cast<DWORD>(std::size(name));
    return GetComputerNameW(name, &size) ? device_name(utf8_name({name, size}), "Windows") : "Windows";
}
#endif
