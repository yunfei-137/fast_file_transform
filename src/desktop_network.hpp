#pragma once

#include <windows.h>
#include <winhttp.h>
#include <array>
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <ostream>
#include <istream>
#include <sstream>
#include <string>
#include <string_view>

namespace desktop_net {
struct Reply {
    DWORD status = 0;
    std::string body;
    std::wstring revision;
    std::wstring name;
};

struct Handle {
    HINTERNET value;
    ~Handle() { if (value) WinHttpCloseHandle(value); }
};

inline Reply request(std::wstring_view origin, std::wstring_view secret, std::wstring_view device,
                     const wchar_t* operation, bool post = false, std::wstring_view extras = {},
                     std::string_view text = {}, std::ostream* into = nullptr,
                     std::istream* source = nullptr, DWORD source_size = 0) {
    URL_COMPONENTSW address{};
    address.dwStructSize = sizeof address;
    address.dwHostNameLength = DWORD(-1);
    if (!WinHttpCrackUrl(origin.data(), static_cast<DWORD>(origin.size()), 0, &address)) return {};
    const std::wstring host(address.lpszHostName, address.dwHostNameLength);
    Handle session{WinHttpOpen(L"LanTransfer Desktop/0.6", WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.value) return {};
    WinHttpSetTimeouts(session.value, 1800, 2400, 12000, 15000);
    Handle connected{WinHttpConnect(session.value, host.c_str(), address.nPort, 0)};
    if (!connected.value) return {};
    const std::wstring url = std::wstring(L"/api/desktop/") + operation;
    Handle pending{WinHttpOpenRequest(connected.value, post ? L"POST" : L"GET", url.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0)};
    if (!pending.value) return {};
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(pending.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);
    std::wstring headers = L"X-Desktop-Key: ";
    headers += secret;
    headers += L"\r\nX-Paired-Device: ";
    headers += device;
    headers += L"\r\n";
    headers += extras;
    if (!WinHttpSendRequest(pending.value, headers.c_str(), static_cast<DWORD>(headers.size()),
                            text.empty() ? nullptr : const_cast<char*>(text.data()),
                            static_cast<DWORD>(text.size()), source ? source_size : static_cast<DWORD>(text.size()), 0)) return {};
    std::array<char, 256 * 1024> buffer;
    if (source) {
        DWORD remaining = source_size;
        while (remaining) {
            const auto length = std::min<DWORD>(remaining, static_cast<DWORD>(buffer.size()));
            if (!source->read(buffer.data(), length)) return {};
            DWORD written = 0;
            if (!WinHttpWriteData(pending.value, buffer.data(), length, &written) || written != length) return {};
            remaining -= written;
        }
    }
    if (!WinHttpReceiveResponse(pending.value, nullptr)) return {};
    Reply reply;
    DWORD bytes = sizeof(reply.status);
    if (!WinHttpQueryHeaders(pending.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &reply.status, &bytes, WINHTTP_NO_HEADER_INDEX)) return {};
    wchar_t revision[32]{};
    bytes = sizeof revision;
    if (WinHttpQueryHeaders(pending.value, WINHTTP_QUERY_CUSTOM, L"X-Clipboard-Revision", revision, &bytes, WINHTTP_NO_HEADER_INDEX)) {
        reply.revision = revision;
    }
    wchar_t name[768]{};
    bytes = sizeof name;
    if (WinHttpQueryHeaders(pending.value, WINHTTP_QUERY_CUSTOM, L"X-Mobile-Name", name, &bytes, WINHTTP_NO_HEADER_INDEX)) reply.name = name;
    if (reply.status != 200) return reply;
    wchar_t amount[32]{};
    bytes = sizeof amount;
    if (!WinHttpQueryHeaders(pending.value, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                             amount, &bytes, WINHTTP_NO_HEADER_INDEX)) return {};
    wchar_t* end = nullptr;
    const auto expected = std::wcstoull(amount, &end, 10);
    if (end == amount || *end) return {};
    std::uint64_t received = 0;
    for (;;) {
        DWORD count = 0;
        if (!WinHttpReadData(pending.value, buffer.data(), static_cast<DWORD>(buffer.size()), &count)) return {};
        if (!count) break;
        received += count;
        if (received > expected) return {};
        if (into) {
            into->write(buffer.data(), count);
            if (!*into) return {};
        } else {
            if (reply.body.size() + count > 512 * 1024) return {};
            reply.body.append(buffer.data(), count);
        }
    }
    return received == expected ? reply : Reply{};
}
}  // namespace desktop_net
