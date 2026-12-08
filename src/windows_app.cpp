#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <bcrypt.h>
#include "identity.hpp"
#include "desktop_network.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <limits>
#include <cstring>
#include <windowsx.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
enum Control { start = 101, stop, web, copy_key, inbox, outbox, publish, settings, address_label, devices, usb,
    brand, host_label, code_label, recipient_label, file_view, path_label, refresh_files, parent_folder,
    open_file, save_file, receive_location, share_location, sync_clipboard, phone_files, preview_field, allow_import, file_search, list_mode };
HWND address, url_field, key_field, status_field, recipient_list, explorer;
HFONT title_font, code_font;
HBRUSH surface;
HANDLE process = nullptr;
HANDLE output = nullptr;
std::wstring url, key;
std::string pending;
fs::path directory;
fs::path receive_directory, shared_directory;
std::wstring admin_key;
DWORD last_clipboard_change = 0;
bool auto_sync = false, sync_pending = false;
std::string clipboard_outbound;
fs::path clipboard_file;
bool share_writable = false;
std::wstring sync_device, clipboard_revision;
struct Recipient {
    std::string id;
    std::wstring name;
    bool operator==(const Recipient&) const = default;
};
std::vector<Recipient> recipients;

std::wstring wide(std::string_view utf8) {
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring result(length, L'\0');
    if (length) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), result.data(), length);
    return result;
}

std::wstring new_key() {
    unsigned char bytes[16]{};
    if (BCryptGenRandom(nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    std::wstring key;
    for (auto byte : bytes) {
        key += L"0123456789abcdef"[byte >> 4];
        key += L"0123456789abcdef"[byte & 15];
    }
    return key;
}

fs::path configured_path(const wchar_t* name) {
    std::ifstream file(directory / L"data" / name, std::ios::binary);
    std::string value;
    std::getline(file, value);
    return wide(value);
}

fs::path receive_path() { return receive_directory.empty() ? directory / L"data" / L"inbox" : receive_directory; }
fs::path share_path() { return shared_directory.empty() ? directory / L"data" / L"outbox" : shared_directory; }

Recipient selected_recipient() {
    const auto index = SendMessageW(recipient_list, LB_GETCURSEL, 0, 0);
    if (index < 0 || static_cast<std::size_t>(index) >= recipients.size()) return {};
    return recipients[static_cast<std::size_t>(index)];
}

void load_recipients() {
    std::vector<Recipient> next{{{}, L"所有已配对设备 · 共享文件"}};
    std::error_code error;
    for (const auto& file : fs::directory_iterator(directory / "data" / "devices", error)) {
        if (!public_device_id(file.path().filename().string()) || !fs::is_regular_file(file.symlink_status(error))) continue;
        const auto changed = file.last_write_time(error);
        if (error || fs::file_time_type::clock::now() - changed >= std::chrono::days(180)) continue;
        const auto record = read_device(file.path());
        if (!public_device_id(record.id)) continue;
        next.push_back({record.id, wide(device_name(record.name, device_name(record.platform, "设备")))});
    }
    std::sort(next.begin() + 1, next.end(), [](const auto& left, const auto& right) {
        return left.name == right.name ? left.id < right.id : left.name < right.name;
    });
    if (next == recipients) return;
    const auto prior = selected_recipient().id;
    recipients = std::move(next);
    SendMessageW(recipient_list, LB_RESETCONTENT, 0, 0);
    std::size_t selection = 0;
    for (std::size_t index = 0; index < recipients.size(); ++index) {
        SendMessageW(recipient_list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(recipients[index].name.c_str()));
        if (recipients[index].id == prior) selection = index;
    }
    SendMessageW(recipient_list, LB_SETCURSEL, selection, 0);
}

std::wstring local_address() {
    ULONG size = 16 * 1024;
    std::vector<unsigned char> storage(size);
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
    const auto flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    auto result = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    if (result == ERROR_BUFFER_OVERFLOW) {
        storage.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
        result = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    }
    if (result != NO_ERROR) return L"127.0.0.1";
    for (const auto type : std::array<IFTYPE, 2>{IF_TYPE_IEEE80211, IF_TYPE_ETHERNET_CSMACD}) {
        for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
            if (adapter->IfType != type || adapter->OperStatus != IfOperStatusUp) continue;
            for (auto* item = adapter->FirstUnicastAddress; item; item = item->Next) {
                if (!item->Address.lpSockaddr || item->Address.lpSockaddr->sa_family != AF_INET) continue;
                const auto& address = reinterpret_cast<const sockaddr_in*>(item->Address.lpSockaddr)->sin_addr;
                const auto host = ntohl(address.s_addr);
                const auto first = host >> 24, second = (host >> 16) & 255;
                if (first != 10 && !(first == 172 && second >= 16 && second <= 31) && !(first == 192 && second == 168)) continue;
                wchar_t value[INET_ADDRSTRLEN]{};
                if (InetNtopW(AF_INET, &address, value, INET_ADDRSTRLEN)) return value;
            }
        }
    }
    return L"127.0.0.1";
}

void status(const wchar_t* message) { SetWindowTextW(status_field, message); }

void update_buttons(HWND window) {
    EnableWindow(address, !process);
    EnableWindow(GetDlgItem(window, start), !process);
    EnableWindow(GetDlgItem(window, stop), process != nullptr);
    EnableWindow(GetDlgItem(window, web), !url.empty());
    EnableWindow(GetDlgItem(window, copy_key), !key.empty());
    for (const int id : {inbox, outbox, publish}) EnableWindow(GetDlgItem(window, id), !key.empty());
}

void clear_host(HWND window, const wchar_t* message) {
    if (process) CloseHandle(process);
    if (output) CloseHandle(output);
    process = output = nullptr;
    url.clear();
    key.clear();
    pending.clear();
    SetWindowTextW(url_field, L"");
    SetWindowTextW(key_field, L"");
    status(message);
    update_buttons(window);
}

void read_host(HWND window) {
    if (!process) return;
    DWORD available = 0;
    char buffer[2048];
    while (PeekNamedPipe(output, nullptr, 0, nullptr, &available, nullptr) && available) {
        DWORD read = 0;
        if (!ReadFile(output, buffer, std::min<DWORD>(available, sizeof buffer), &read, nullptr) || !read) break;
        pending.append(buffer, read);
        for (auto end = pending.find('\n'); end != pending.npos; end = pending.find('\n')) {
            auto line = pending.substr(0, end);
            pending.erase(0, end + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.starts_with("Open http://")) {
                url.assign(line.begin() + 5, line.end());
                SetWindowTextW(url_field, url.c_str());
            } else if (line.starts_with("Pairing code: ")) {
                key.assign(line.begin() + 14, line.end());
                const auto readable = key.substr(0, 3) + L" " + key.substr(3);
                SetWindowTextW(key_field, readable.c_str());
                status(L"服务运行中 · 已记住的设备可直接连接");
                update_buttons(window);
            }
        }
        if (pending.size() > 8192) pending.clear();
    }
    if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
        clear_host(window, L"服务已退出。请检查监听地址、端口 8765 和数据目录。");
    }
}

void start_host(HWND window) {
    if (process) return;
    wchar_t ip[32]{};
    GetWindowTextW(address, ip, static_cast<int>(std::size(ip)));
    const std::wstring selected = *ip ? std::wstring(ip) : local_address();
    if (selected.find_first_not_of(L"0123456789.") != selected.npos || selected == L"0.0.0.0") {
        status(L"请输入具体的 IPv4 地址。USB 测试可使用 127.0.0.1。");
        return;
    }
    const auto exe = directory / L"lan-transfer.exe";
    const auto data = directory / L"data";
    admin_key = new_key();
    if (admin_key.empty()) { status(L"无法生成桌面连接密钥。"); return; }
    clipboard_revision.clear();
    auto args = L"\"" + exe.wstring() + L"\" --listen " + selected + L" --port 8765 --root \"" + data.wstring() + L"\" --desktop-key " + admin_key;
    if (!receive_directory.empty()) args += L" --inbox \"" + receive_directory.wstring() + L"\"";
    if (!shared_directory.empty()) args += L" --share \"" + shared_directory.wstring() + L"\"";
    if (share_writable) args += L" --share-write 1";
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE write = nullptr;
    if (!CreatePipe(&output, &write, &attributes, 0)) {
        status(L"无法创建主机输出管道。");
        return;
    }
    const HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     &attributes, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW settings{};
    settings.cb = sizeof settings;
    settings.dwFlags = STARTF_USESTDHANDLES;
    settings.hStdOutput = write;
    settings.hStdError = write;
    settings.hStdInput = input;
    PROCESS_INFORMATION launched{};
    const bool launched_ok = input != INVALID_HANDLE_VALUE && SetHandleInformation(output, HANDLE_FLAG_INHERIT, 0) &&
        CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                       nullptr, directory.c_str(), &settings, &launched);
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    CloseHandle(write);
    if (!launched_ok) {
        clear_host(window, L"无法启动主机。请确认两个 EXE 位于同一目录。");
        return;
    }
    CloseHandle(launched.hThread);
    process = launched.hProcess;
    status(L"正在启动传输服务…");
    update_buttons(window);
}

void stop_host(HWND window) {
    if (!process) return;
    TerminateProcess(process, 0);
    WaitForSingleObject(process, 1500);
    clear_host(window, L"服务已停止");
}

void open(HWND window, const wchar_t* target) {
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(window, L"open", target, nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        status(L"Windows 无法打开此地址或文件夹。");
    }
}

void copy(HWND window, const std::wstring& value, const wchar_t* notice = L"已复制临时码") {
    if (!OpenClipboard(window)) { status(L"剪贴板暂不可用。"); return; }
    const auto bytes = (value.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory) {
        if (auto* text = static_cast<wchar_t*>(GlobalLock(memory))) {
            std::copy(value.c_str(), value.c_str() + value.size() + 1, text);
            GlobalUnlock(memory);
            if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory)) {
                memory = nullptr;
                last_clipboard_change = GetClipboardSequenceNumber();
                status(notice);
            }
        }
        if (memory) GlobalFree(memory);
    }
    CloseClipboard();
}

struct PublishJob { HWND window; fs::path source; Recipient recipient; };

DWORD WINAPI publish_worker(void* data) {
    const auto job = *static_cast<PublishJob*>(data);
    delete static_cast<PublishJob*>(data);
    const auto root = directory / L"data";
    const auto parent = job.recipient.id.empty() ? root / L"outbox" : root / L"deliveries" / job.recipient.id;
    const auto target = parent / job.source.filename();
    const auto staging = root / L"staging";
    wchar_t temporary[MAX_PATH]{};
    WPARAM result = 0;
    std::error_code error;
    fs::create_directory(parent, error);
    const auto resolved = fs::canonical(parent, error);
    if (!error && resolved == fs::canonical(root, error) / parent.lexically_relative(root) &&
        GetTempFileNameW(staging.c_str(), L"pub", 0, temporary)) {
        if (CopyFileW(job.source.c_str(), temporary, FALSE)) {
            if (MoveFileW(temporary, target.c_str())) result = 1;
            else if (GetLastError() == ERROR_ALREADY_EXISTS || GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) result = 2;
        }
        DeleteFileW(temporary);
    }
    PostMessageW(job.window, WM_APP, result, 0);
    return 0;
}

bool publishing = false;

void choose_file(HWND window) {
    if (publishing) return;
    std::vector<wchar_t> path(32768);
    OPENFILENAMEW request{};
    request.lStructSize = sizeof request;
    request.hwndOwner = window;
    request.lpstrFile = path.data();
    request.nMaxFile = static_cast<DWORD>(path.size());
    request.lpstrFilter = L"所有文件\0*.*\0";
    request.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&request)) return;
    auto* job = new PublishJob{window, path.data(), selected_recipient()};
    const HANDLE thread = CreateThread(nullptr, 0, publish_worker, job, 0, nullptr);
    if (!thread) {
        delete job;
        status(L"无法启动文件发布。");
        return;
    }
    CloseHandle(thread);
    publishing = true;
    const auto recipient = selected_recipient();
    const auto message = recipient.id.empty() ? L"正在存入共享发件箱…" : L"正在发送给 " + recipient.name + L"…";
    status(message.c_str());
}

struct FileRow {
    std::wstring name;
    std::wstring id;
    fs::path local;
    std::wstring size;
    bool folder;
};
struct ExplorerResult {
    std::wstring device, folder, message, text;
    std::vector<FileRow> rows;
    fs::path open_file;
    bool listing = false, successful = false;
};
struct ClipboardResult { std::wstring device, revision; std::string text; fs::path file; bool updated = false; };
constexpr UINT explorer_message = WM_APP + 1, clipboard_message = WM_APP + 2, import_message = WM_APP + 3;
std::vector<FileRow> rows;
std::vector<FileRow> file_source;
std::vector<std::pair<std::wstring, std::wstring>> phone_path;
fs::path local_path;
bool phone_view = false, explorer_pending = false;
bool import_pending = false;
std::optional<FileRow> dragged_row;

std::wstring encoded_filename(const fs::path& path) {
    const auto name = utf8_name(path.filename().wstring());
    std::wstring value;
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    for (const unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') value += c;
        else { value += L'%'; value += hex[c >> 4]; value += hex[c & 15]; }
    }
    return value;
}

std::wstring size_text(std::uintmax_t size) {
    if (size >= 1024 * 1024) return std::to_wstring(size / (1024 * 1024)) + L" MB";
    if (size >= 1024) return std::to_wstring(size / 1024) + L" KB";
    return std::to_wstring(size) + L" B";
}

void display_rows(std::vector<FileRow> values) {
    file_source = values;
    wchar_t filter[128]{};
    if (const auto search = GetDlgItem(GetParent(explorer), file_search)) GetWindowTextW(search, filter, 128);
    std::wstring lowered(filter);
    if (!lowered.empty()) {
        CharLowerBuffW(lowered.data(), static_cast<DWORD>(lowered.size()));
        std::erase_if(values, [&](const FileRow& item) {
            auto name = item.name;
            CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
            return name.find(lowered) == name.npos;
        });
    }
    std::wstring selected;
    const auto index = ListView_GetNextItem(explorer, -1, LVNI_SELECTED);
    if (index >= 0 && static_cast<std::size_t>(index) < rows.size()) selected = rows[index].name;
    std::sort(values.begin(), values.end(), [](const auto& a, const auto& b) {
        return a.folder != b.folder ? a.folder : CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    rows = std::move(values);
    ListView_DeleteAllItems(explorer);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        LVITEMW item{};
        item.mask = LVIF_TEXT | LVIF_IMAGE;
        item.iItem = static_cast<int>(i);
        item.pszText = rows[i].name.data();
        SHFILEINFOW icon{};
        SHGetFileInfoW(rows[i].name.c_str(), rows[i].folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL,
                       &icon, sizeof icon, SHGFI_USEFILEATTRIBUTES | SHGFI_SMALLICON | SHGFI_SYSICONINDEX);
        item.iImage = icon.iIcon;
        ListView_InsertItem(explorer, &item);
        std::wstring type = rows[i].folder ? L"文件夹" : fs::path(rows[i].name).extension().wstring();
        if (type.empty()) type = L"文件";
        ListView_SetItemText(explorer, item.iItem, 1, type.data());
        ListView_SetItemText(explorer, item.iItem, 2, rows[i].size.data());
        if (rows[i].name == selected) ListView_SetItemState(explorer, item.iItem, LVIS_SELECTED, LVIS_SELECTED);
    }
}

std::wstring decoded_name(std::string_view encoded) {
    std::string name;
    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] != '%') { name += encoded[i]; continue; }
        if (i + 2 >= encoded.size()) return {};
        const auto hi = digit(encoded[i + 1]), lo = digit(encoded[i + 2]);
        if (hi < 0 || lo < 0) return {};
        name += static_cast<char>(hi * 16 + lo);
        i += 2;
    }
    return wide(name);
}

std::vector<FileRow> phone_rows(const std::string& body) {
    std::vector<FileRow> result;
    std::istringstream lines(body);
    for (std::string line; std::getline(lines, line);) {
        std::istringstream fields(line);
        std::string type, size, id, escaped;
        if (!std::getline(fields, type, '\t') || !std::getline(fields, size, '\t') ||
            !std::getline(fields, id, '\t') || !std::getline(fields, escaped) || !public_device_id(id)) continue;
        auto name = decoded_name(escaped);
        if (name.empty() || name.find_first_of(L"\r\n\t") != name.npos) continue;
        std::wstring length;
        try { if (!size.empty() && size.front() != '-' && type != "D") length = size_text(std::stoull(size)); }
        catch (const std::exception&) { }
        result.push_back({std::move(name), wide(id), {}, std::move(length), type == "D"});
    }
    return result;
}

bool safe_leaf(std::wstring_view name) {
    if (name.empty() || name.size() > 250 || name.front() == L' ' || name.back() == L'.' || name.back() == L' ' ||
        name.find_first_of(L"\\/:*?\"<>|") != name.npos) return false;
    return std::none_of(name.begin(), name.end(), [](wchar_t ch) { return ch < 32; });
}

std::optional<std::wstring> send_to_device(std::wstring_view host, std::wstring_view key, std::wstring_view device,
                                           const fs::path& file, std::wstring_view entry, bool clipboard) {
    const auto name = file.filename().wstring();
    if (!safe_leaf(name)) return {};
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(file, error)) || error) return {};
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto length = input.tellg();
    const auto limit = clipboard ? 128ULL * 1024 * 1024 : std::numeric_limits<DWORD>::max() - 1ULL;
    if (length < 0 || static_cast<std::uint64_t>(length) > limit || !input.seekg(0)) return {};
    auto headers = L"X-Mobile-Name: " + encoded_filename(file) + L"\r\n";
    if (!clipboard) headers += L"X-Mobile-Entry: " + std::wstring(entry) + L"\r\n";
    const auto result = desktop_net::request(host, key, device, clipboard ? L"file-clipboard" : L"import", true, headers,
                                             {}, nullptr, &input, static_cast<DWORD>(length));
    if (result.status != 200) return {};
    if (clipboard) return L"";
    if (!public_device_id(result.body)) return {};
    return wide(result.body);
}

void import_files(HWND window, std::vector<fs::path> files, std::wstring target_folder) {
    if (files.empty()) return;
    const auto recipient = selected_recipient();
    if (!process || recipient.id.empty() || url.empty() || import_pending) {
        status(L"请选择一个在线手机，并等待当前传输结束。");
        return;
    }
    const auto host = url, secret = admin_key, device = wide(recipient.id);
    import_pending = true;
    status(L"正在导入到手机，请保持手机上的近传在前台…");
    std::thread([window, host, secret, device, target_folder, files = std::move(files)] {
        auto result = std::make_unique<std::wstring>();
        unsigned sent = 0, could_not_send = 0;
        for (const auto& file : files) {
            try {
                bool success = false;
                if (const auto id = send_to_device(host, secret, device, file, target_folder, false)) {
                    const auto header = L"X-Mobile-Job: " + *id + L"\r\n";
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(8);
                    while (std::chrono::steady_clock::now() < deadline) {
                        const auto response = desktop_net::request(host, secret, device, L"result", false, header);
                        if (response.status == 202) { std::this_thread::sleep_for(std::chrono::milliseconds(400)); continue; }
                        success = response.status == 200;
                        break;
                    }
                }
                if (success) ++sent;
                else ++could_not_send;
            } catch (const std::exception&) { ++could_not_send; }
        }
        *result = L"已导入 " + std::to_wstring(sent) + L" 个文件";
        if (could_not_send) *result += L"，未完成 " + std::to_wstring(could_not_send) + L" 个。请检查手机目录写权限、同名文件和文件大小。";
        if (PostMessageW(window, import_message, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
    }).detach();
}

std::wstring current_phone_folder() { return phone_path.empty() ? L"root" : phone_path.back().first; }

std::vector<fs::path> dropped_paths(HDROP drop, UINT maximum) {
    std::vector<fs::path> files;
    const auto count = DragQueryFileW(drop, 0xffffffffU, nullptr, 0);
    if (count > maximum) return files;
    for (UINT index = 0; index < count; ++index) {
        std::wstring path(DragQueryFileW(drop, index, nullptr, 0) + 1, L'\0');
        path.resize(DragQueryFileW(drop, index, path.data(), static_cast<UINT>(path.size())));
        if (!path.empty()) files.emplace_back(path);
    }
    return files;
}

bool copy_file_clipboard(HWND window, const fs::path& file) {
    const auto path = file.wstring();
    const auto bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!memory) return false;
    if (const auto payload = static_cast<unsigned char*>(GlobalLock(memory))) {
        auto* header = reinterpret_cast<DROPFILES*>(payload);
        header->pFiles = sizeof(DROPFILES);
        header->fWide = TRUE;
        std::memcpy(payload + sizeof(DROPFILES), path.data(), path.size() * sizeof(wchar_t));
        GlobalUnlock(memory);
        if (OpenClipboard(window)) {
            const bool success = EmptyClipboard() && SetClipboardData(CF_HDROP, memory);
            if (success) last_clipboard_change = GetClipboardSequenceNumber();
            CloseClipboard();
            if (success) { status(L"收到手机文件，可在资源管理器中粘贴。"); return true; }
        }
    }
    GlobalFree(memory);
    return false;
}

void expire_file_clipboard(const fs::path& root) {
    std::error_code error;
    const auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24);
    for (const auto& folder : fs::directory_iterator(root, fs::directory_options::skip_permission_denied, error)) {
        if (!public_device_id(utf8_name(folder.path().filename().wstring())) ||
            !fs::is_directory(folder.symlink_status(error)) || error || fs::canonical(folder, error) != fs::canonical(root, error) / folder.path().filename()) continue;
        for (const auto& file : fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, error)) {
            if (fs::is_regular_file(file.symlink_status(error)) && !error && file.last_write_time(error) < cutoff && !error) fs::remove(file, error);
        }
        fs::remove(folder, error);
    }
}

void remote_explorer(HWND window, bool listing, const FileRow* file = nullptr, bool preview = false) {
    const auto selected = selected_recipient();
    if (explorer_pending) {
        if (!listing) status(L"目录正在刷新，完成后可继续预览或保存。");
        return;
    }
    if (!process || url.empty() || selected.id.empty()) {
        status(L"先启动主机并选择已记住的手机。");
        return;
    }
    const auto folder = phone_path.empty() ? L"root" : phone_path.back().first;
    const auto entry = listing ? folder : file->id;
    const auto host = url, secret = admin_key, device = wide(selected.id);
    fs::path destination;
    if (!listing && !preview) {
        if (!safe_leaf(file->name)) { status(L"该名称不适用于 Windows，无法原名保存。"); return; }
        destination = receive_path() / file->name;
    }
    std::wstring extension;
    if (preview) {
        extension = fs::path(file->name).extension().wstring();
        for (auto& letter : extension) if (letter >= L'A' && letter <= L'Z') letter += L'a' - L'A';
        const std::wstring_view supported = L" .txt .md .csv .json .log .png .jpeg .jpg .bmp .gif .webp .mp4 .mp3 .wav .webm ";
        if (extension.empty() || supported.find(L" " + extension + L" ") == supported.npos) {
            status(L"此格式可下载后查看。"); return;
        }
    }
    explorer_pending = true;
    std::thread([window, listing, preview, folder, entry, host, secret, device, destination, extension] {
        auto result = std::make_unique<ExplorerResult>();
        result->device = device;
        result->folder = folder;
        result->listing = listing;
        result->message = L"手机目录暂不可用，请在手机端共享一个文件夹并保持近传在前台。";
        try {
            const std::wstring extra = std::wstring(L"X-Mobile-Operation: ") + (listing ? L"list" : L"file") + L"\r\nX-Mobile-Entry: " + entry + L"\r\n";
            const auto queued = desktop_net::request(host, secret, device, L"job", true, extra);
            if (queued.status == 200 && public_device_id(queued.body)) {
                const auto poll = L"X-Mobile-Job: " + wide(queued.body) + L"\r\n";
                const bool textual = preview && (extension == L".txt" || extension == L".md" || extension == L".csv" || extension == L".json" || extension == L".log");
                const auto temporary = !listing && !textual ? (preview ? directory / "data" / "staging" / (L"preview-" + new_key() + extension) :
                    destination.parent_path() / (L".near-copy-" + new_key() + L".part")) : fs::path{};
                const auto deadline = std::chrono::steady_clock::now() + (listing ? std::chrono::seconds(14) : std::chrono::minutes(8));
                while (std::chrono::steady_clock::now() < deadline) {
                    std::ofstream staging;
                    if (!temporary.empty()) staging.open(temporary, std::ios::binary);
                    if (!temporary.empty() && !staging) break;
                    const auto answer = desktop_net::request(host, secret, device, L"result", false, poll, {}, staging.is_open() ? &staging : nullptr);
                    if (staging.is_open()) staging.close();
                    if (answer.status == 202) { std::this_thread::sleep_for(std::chrono::milliseconds(400)); continue; }
                    if (answer.status == 200) {
                        if (listing) { result->rows = phone_rows(answer.body); result->successful = true; }
                        else if (textual) { result->text = wide(std::string_view(answer.body).substr(0, 64 * 1024)); result->successful = true; }
                        else if (preview) { result->open_file = temporary; result->successful = true; }
                        else if (MoveFileW(temporary.c_str(), destination.c_str())) { result->message = L"文件已保存到收件目录。"; result->successful = true; }
                        else result->message = L"无法保存，收件目录可能已有同名文件。";
                    } else if (!listing) result->message = L"无法读取手机文件。请刷新目录后重试。";
                    break;
                }
                if (!temporary.empty() && result->open_file.empty()) { std::error_code ignored; fs::remove(temporary, ignored); }
            }
        } catch (const std::exception&) { result->message = L"文件操作失败。"; }
        if (PostMessageW(window, explorer_message, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
    }).detach();
}

void refresh_explorer(HWND window) {
    if (phone_view) {
        const auto recipient = selected_recipient();
        std::wstring path = recipient.name.empty() ? L"手机文件" : recipient.name;
        for (const auto& level : phone_path) path += L" / " + level.second;
        SetDlgItemTextW(window, path_label, path.c_str());
        remote_explorer(window, true);
        return;
    }
    if (local_path.empty()) local_path = receive_path();
    SetDlgItemTextW(window, path_label, local_path.c_str());
    std::vector<FileRow> values;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(local_path, error)) {
        const auto name = entry.path().filename().wstring();
        if (name == L".near-transfer-staging" || name.starts_with(L".near-copy-")) continue;
        const auto info = entry.symlink_status(error);
        if (error || (!fs::is_directory(info) && !fs::is_regular_file(info))) continue;
        const bool folder = fs::is_directory(info);
        const auto size = folder ? 0 : entry.file_size(error);
        if (error) continue;
        values.push_back({name, {}, entry.path(), folder ? L"" : size_text(size), folder});
        if (values.size() >= 3000) break;
    }
    display_rows(std::move(values));
}

void choose_directory(HWND window, bool shared) {
    if (process) { status(L"请先停止服务，再更改共享或接收目录。"); return; }
    BROWSEINFOW picker{};
    picker.hwndOwner = window;
    picker.lpszTitle = shared ? L"选择允许已配对设备浏览的电脑文件夹" : L"选择 Windows 收件文件夹";
    picker.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    const auto selected = SHBrowseForFolderW(&picker);
    if (!selected) return;
    wchar_t path[MAX_PATH]{};
    const auto success = SHGetPathFromIDListW(selected, path);
    CoTaskMemFree(selected);
    if (!success) { status(L"无法使用此目录。"); return; }
    std::error_code error;
    fs::create_directories(directory / "data", error);
    std::ofstream file(directory / "data" / (shared ? "share-path.txt" : "receive-path.txt"), std::ios::binary);
    file << utf8_name(path) << '\n';
    file.close();
    if (!file) { status(L"无法保存目录设置。"); return; }
    if (shared) shared_directory = path;
    else receive_directory = path;
    local_path = path;
    phone_view = false;
    refresh_explorer(window);
    status(shared ? L"共享目录已保存。启动后，手机在「电脑文件」浏览。" : L"收件目录已保存，下次启动时生效。");
}

void capture_clipboard(HWND window) {
    if (!auto_sync || selected_recipient().id.empty() || GetClipboardSequenceNumber() == last_clipboard_change) return;
    if (!OpenClipboard(window)) return;
    if (const auto data = GetClipboardData(CF_HDROP)) {
        const auto files = dropped_paths(static_cast<HDROP>(data), 1);
        clipboard_outbound.clear();
        clipboard_file = files.empty() ? fs::path{} : files.front();
    } else if (const auto data = GetClipboardData(CF_UNICODETEXT)) {
        clipboard_file.clear();
        if (const auto chars = static_cast<const wchar_t*>(GlobalLock(data))) {
            const auto capacity = GlobalSize(data) / sizeof(wchar_t);
            const auto end = std::find(chars, chars + capacity, L'\0');
            if (end != chars + capacity && end - chars <= 32768) {
                auto text = utf8_name({chars, static_cast<std::size_t>(end - chars)});
                if (text.size() <= 32768) clipboard_outbound = std::move(text);
            }
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
}

void sync_text(HWND window) {
    const auto device = wide(selected_recipient().id);
    if (device != sync_device) { sync_device = device; clipboard_outbound.clear(); clipboard_file.clear(); clipboard_revision.clear(); }
    if (!auto_sync || !process || url.empty() || device.empty() || sync_pending) return;
    sync_pending = true;
    const auto host = url, key = admin_key, previous = clipboard_revision;
    const auto outbound = std::exchange(clipboard_outbound, {});
    const auto file = std::exchange(clipboard_file, {});
    std::thread([window, host, key, device, previous, outbound, file] {
        auto result = std::make_unique<ClipboardResult>();
        result->device = device;
        if (!file.empty()) try { send_to_device(host, key, device, file, {}, true); } catch (const std::exception&) { }
        if (!outbound.empty()) desktop_net::request(host, key, device, L"clipboard", true, L"X-Sync-Text: 1\r\n", outbound);
        const auto header = L"X-Clipboard-Revision: " + previous + L"\r\n";
        const auto reply = desktop_net::request(host, key, device, L"clipboard", false, header);
        result->updated = reply.status == 200;
        result->text = reply.body;
        result->revision = reply.revision;
        try {
            const auto base = directory / "data" / "staging";
            const auto temporary = base / (L"clipboard-" + new_key() + L".part");
            std::ofstream stream(temporary, std::ios::binary);
            if (stream) {
                const auto download = desktop_net::request(host, key, device, L"file-clipboard", false, header, {}, &stream);
                stream.close();
                const auto name = decoded_name(utf8_name(download.name));
                std::error_code error;
                if (download.status == 200 && stream && safe_leaf(name)) {
                    const auto clipboard_root = base / "clipboard";
                    expire_file_clipboard(clipboard_root);
                    const auto parent = clipboard_root / new_key();
                    fs::create_directories(parent, error);
                    const auto final = parent / name;
                    if (!error && MoveFileW(temporary.c_str(), final.c_str())) {
                        result->file = final;
                        result->revision = download.revision;
                        result->updated = true;
                    }
                }
                fs::remove(temporary, error);
            }
        } catch (const std::exception&) { }
        if (PostMessageW(window, clipboard_message, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
    }).detach();
}

HWND control(HWND window, const wchar_t* klass, const wchar_t* text,
             DWORD style, int id, int x, int y, int width, int height) {
    if (std::wstring_view(klass) == L"BUTTON" && (style & BS_TYPEMASK) != BS_AUTOCHECKBOX) style |= BS_OWNERDRAW;
    const auto child = CreateWindowExW(0, klass, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
                                      window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
    SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return child;
}

void layout(HWND window, int width, int height) {
    constexpr int sidebar = 246;
    const int right = sidebar + 20;
    const int span = std::max(520, width - right - 20);
    const auto move = [&](int id, int x, int y, int w, int h) { MoveWindow(GetDlgItem(window, id), x, y, w, h, TRUE); };
    move(brand, 18, 15, 190, 35);
    move(host_label, 19, 57, 220, 20);
    move(start, 18, 88, 104, 32);
    move(stop, 126, 88, 95, 32);
    move(code_label, 20, 137, 145, 19);
    MoveWindow(key_field, 18, 156, 136, 38, TRUE);
    move(copy_key, 157, 156, 64, 33);
    MoveWindow(url_field, 18, 197, 221, 23, TRUE);
    move(recipient_label, 18, 231, 210, 22);
    move(devices, 18, 255, 218, std::max(86, height - 421));
    move(sync_clipboard, 18, height - 122, 218, 29);
    move(allow_import, 18, height - 150, 218, 27);
    move(settings, 18, height - 85, 104, 31);
    move(usb, 126, height - 85, 110, 31);
    move(address_label, 18, height - 46, 218, 18);
    MoveWindow(address, 17, height - 25, 218, 22, TRUE);
    move(inbox, right, 17, 105, 38);
    move(outbox, right + 111, 17, 111, 38);
    move(phone_files, right + 228, 17, 105, 38);
    move(web, right + 339, 17, 107, 38);
    move(parent_folder, right, 70, 74, 30);
    move(refresh_files, right + 80, 70, 78, 30);
    move(path_label, right + 170, 77, span - 320, 24);
    move(list_mode, right + span - 150, 67, 60, 29);
    move(file_search, right + span - 87, 70, 87, 24);
    move(file_view, right, 113, span, std::max(160, height - 283));
    ListView_SetColumnWidth(explorer, 0, span - 202);
    move(preview_field, right, height - 162, span, 67);
    move(open_file, right, height - 82, 85, 34);
    move(save_file, right + 91, height - 82, 96, 34);
    move(publish, right + 192, height - 82, 101, 34);
    move(receive_location, right + 300, height - 82, 98, 34);
    move(share_location, right + 405, height - 82, 111, 34);
    MoveWindow(status_field, right, height - 35, span, 25, TRUE);
}

bool over(HWND window, int control_id, POINT point) {
    ClientToScreen(window, &point);
    RECT rectangle{};
    return GetWindowRect(GetDlgItem(window, control_id), &rectangle) && PtInRect(&rectangle, point);
}

const FileRow* folder_at(HWND window, POINT point) {
    if (!over(window, file_view, point)) return nullptr;
    ClientToScreen(window, &point);
    ScreenToClient(explorer, &point);
    LVHITTESTINFO hit{};
    hit.pt = point;
    const int index = ListView_HitTest(explorer, &hit);
    return index >= 0 && static_cast<std::size_t>(index) < rows.size() && rows[index].folder ? &rows[index] : nullptr;
}

void drop_files(HWND window, std::vector<fs::path> files, POINT point) {
    if (files.empty()) { status(L"一次最多拖入 16 个文件。"); return; }
    const bool inbox_target = over(window, inbox, point);
    const bool shared_target = over(window, outbox, point);
    if (!inbox_target && !shared_target && (phone_view || over(window, phone_files, point))) {
        auto destination = phone_view ? current_phone_folder() : L"root";
        if (phone_view) if (const auto row = folder_at(window, point)) destination = row->id;
        import_files(window, std::move(files), destination);
        return;
    }
    const auto row = !phone_view && !inbox_target && !shared_target ? folder_at(window, point) : nullptr;
    const auto destination = inbox_target ? receive_path() : shared_target ? share_path() : row ? row->local : local_path;
    if (destination.empty() || import_pending) return;
    import_pending = true;
    std::thread([window, destination, files = std::move(files)] {
        unsigned copied = 0;
        std::error_code error;
        fs::create_directories(destination, error);
        for (const auto& file : files) {
            if (fs::is_regular_file(fs::symlink_status(file, error)) && !error &&
                CopyFileW(file.c_str(), (destination / file.filename()).c_str(), TRUE)) ++copied;
        }
        auto result = std::make_unique<std::wstring>(L"已复制 " + std::to_wstring(copied) + L" 个文件");
        if (copied < files.size()) *result += L"，已有同名文件或不可读取的来源已跳过。";
        if (PostMessageW(window, import_message, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
    }).detach();
}

class ExplorerDropTarget final : public IDropTarget {
public:
    explicit ExplorerDropTarget(HWND window) : window_(window) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDropTarget) return E_NOINTERFACE;
        *object = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = --references_;
        if (count == 0) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        auto request = file_format();
        accepts_ = data && data->QueryGetData(&request) == S_OK;
        choose_effect(effect);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override { choose_effect(effect); return S_OK; }
    HRESULT STDMETHODCALLTYPE DragLeave() override { accepts_ = false; return S_OK; }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL point, DWORD* effect) override {
        choose_effect(effect);
        if (!data || !effect || *effect == DROPEFFECT_NONE) return S_OK;
        auto request = file_format();
        STGMEDIUM medium{};
        if (FAILED(data->GetData(&request, &medium))) { *effect = DROPEFFECT_NONE; return S_OK; }
        auto paths = dropped_paths(static_cast<HDROP>(medium.hGlobal), 16);
        ReleaseStgMedium(&medium);
        POINT position{point.x, point.y};
        ScreenToClient(window_, &position);
        if (paths.empty()) *effect = DROPEFFECT_NONE;
        drop_files(window_, std::move(paths), position);
        accepts_ = false;
        return S_OK;
    }

private:
    static FORMATETC file_format() { return {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }
    void choose_effect(DWORD* effect) const {
        if (effect) *effect = accepts_ && (*effect & DROPEFFECT_COPY) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    }
    HWND window_;
    ULONG references_ = 1;
    bool accepts_ = false;
};

void choose_import(HWND window) {
    std::vector<wchar_t> chosen(32768);
    OPENFILENAMEW request{};
    request.lStructSize = sizeof request;
    request.hwndOwner = window;
    request.lpstrFile = chosen.data();
    request.nMaxFile = static_cast<DWORD>(chosen.size());
    request.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&request)) import_files(window, {chosen.data()}, current_phone_folder());
}

void interact_file(HWND window, bool download) {
    const auto index = ListView_GetNextItem(explorer, -1, LVNI_SELECTED);
    if (index < 0 || static_cast<std::size_t>(index) >= rows.size()) { status(L"请先选择文件。"); return; }
    const auto entry = rows[index];
    if (entry.folder) {
        if (phone_view) phone_path.emplace_back(entry.id, entry.name);
        else local_path = entry.local;
        display_rows({});
        refresh_explorer(window);
    } else if (phone_view) {
        if (download) { std::error_code error; fs::create_directories(receive_path(), error); }
        status(download ? L"正在从手机保存文件…" : L"正在读取手机文件…");
        remote_explorer(window, false, &entry, !download);
    } else if (!download) {
        const auto extension = entry.local.extension().wstring();
        if (extension == L".txt" || extension == L".md" || extension == L".csv" || extension == L".log" || extension == L".json") {
            std::ifstream stream(entry.local, std::ios::binary);
            std::string data(64 * 1024, '\0');
            stream.read(data.data(), data.size());
            data.resize(static_cast<std::size_t>(stream.gcount()));
            SetDlgItemTextW(window, preview_field, wide(data).c_str());
        } else {
            status(L"可在资源管理器中打开该文件所在位置。");
            open(window, entry.local.parent_path().c_str());
        }
    }
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CREATE: {
        title_font = CreateFontW(-26, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        code_font = CreateFontW(-33, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                0, 0, CLEARTYPE_QUALITY, 0, L"Consolas");
        const auto title = control(window, L"STATIC", L"近传", 0, brand, 24, 20, 185, 36);
        SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(title_font), TRUE);
        const auto host = L"本机 · " + wide(computer_name());
        control(window, L"STATIC", host.c_str(), 0, host_label, 24, 61, 300, 22);
        control(window, L"BUTTON", L"启动无线", WS_TABSTOP, start, 383, 25, 105, 34);
        control(window, L"BUTTON", L"停止", WS_TABSTOP, stop, 497, 25, 78, 34);
        control(window, L"STATIC", L"临时码", 0, code_label, 24, 100, 230, 20);
        key_field = control(window, L"EDIT", L"", WS_TABSTOP | ES_READONLY, 0, 24, 127, 240, 44);
        SendMessageW(key_field, WM_SETFONT, reinterpret_cast<WPARAM>(code_font), TRUE);
        control(window, L"BUTTON", L"复制", WS_TABSTOP, copy_key, 276, 128, 72, 34);
        url_field = control(window, L"EDIT", L"", WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL, 0, 383, 135, 192, 22);
        control(window, L"STATIC", L"选择设备", 0, recipient_label, 24, 192, 390, 24);
        recipient_list = control(window, L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | WS_TABSTOP | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY, devices, 24, 222, 551, 112);
        control(window, L"BUTTON", L"添加文件…", WS_TABSTOP, publish, 24, 350, 131, 39);
        control(window, L"BUTTON", L"接收的文件", WS_TABSTOP, inbox, 165, 350, 129, 39);
        control(window, L"BUTTON", L"打开工作区", WS_TABSTOP, web, 304, 350, 129, 39);
        control(window, L"BUTTON", L"电脑共享", WS_TABSTOP, outbox, 443, 350, 132, 39);
        control(window, L"BUTTON", L"连接设置", WS_TABSTOP, settings, 24, 410, 94, 31);
        control(window, L"BUTTON", L"切换为 USB", WS_TABSTOP, usb, 468, 410, 107, 31);
        status_field = control(window, L"STATIC", L"启动无线后，手机可在附近电脑中发现本机。", 0, 0, 130, 416, 328, 30);
        control(window, L"STATIC", L"留空自动选择网卡 · USB：127.0.0.1", 0, address_label, 24, 454, 317, 23);
        address = control(window, L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 0, 344, 451, 230, 26);
        explorer = control(window, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS | WS_BORDER | WS_TABSTOP, file_view, 0, 0, 10, 10);
        SetWindowTheme(explorer, L"Explorer", nullptr);
        SHFILEINFOW folder_icon{};
        const auto shell_icons = reinterpret_cast<HIMAGELIST>(SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &folder_icon,
              sizeof folder_icon, SHGFI_USEFILEATTRIBUTES | SHGFI_SMALLICON | SHGFI_SYSICONINDEX));
        if (shell_icons) ListView_SetImageList(explorer, shell_icons, LVSIL_SMALL);
        ListView_SetExtendedListViewStyle(explorer, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        int index = 0;
        for (const auto* label : {L"名称", L"类型", L"大小"}) {
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT | LVCF_WIDTH;
            column.pszText = const_cast<wchar_t*>(label);
            column.cx = 100;
            ListView_InsertColumn(explorer, index++, &column);
        }
        control(window, L"STATIC", L"", SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS, path_label, 0, 0, 1, 1);
        control(window, L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY, preview_field, 0, 0, 1, 1);
        control(window, L"BUTTON", L"上一级", WS_TABSTOP, parent_folder, 0, 0, 1, 1);
        control(window, L"BUTTON", L"刷新", WS_TABSTOP, refresh_files, 0, 0, 1, 1);
        control(window, L"BUTTON", L"打开 / 预览", WS_TABSTOP, open_file, 0, 0, 1, 1);
        control(window, L"BUTTON", L"保存到电脑", WS_TABSTOP, save_file, 0, 0, 1, 1);
        control(window, L"BUTTON", L"设置收件夹", WS_TABSTOP, receive_location, 0, 0, 1, 1);
        control(window, L"BUTTON", L"设置共享目录", WS_TABSTOP, share_location, 0, 0, 1, 1);
        control(window, L"BUTTON", L"手机文件", WS_TABSTOP, phone_files, 0, 0, 1, 1);
        control(window, L"BUTTON", L"自动同步剪贴板", WS_TABSTOP | BS_AUTOCHECKBOX, sync_clipboard, 0, 0, 1, 1);
        control(window, L"BUTTON", L"允许手机导入共享目录", WS_TABSTOP | BS_AUTOCHECKBOX, allow_import, 0, 0, 1, 1);
        SendDlgItemMessageW(window, allow_import, BM_SETCHECK, share_writable ? BST_CHECKED : BST_UNCHECKED, 0);
        const auto search = control(window, L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, file_search, 0, 0, 1, 1);
        SendMessageW(search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索"));
        control(window, L"BUTTON", L"网格", WS_TABSTOP, list_mode, 0, 0, 1, 1);
        for (const auto child : {GetDlgItem(window, address_label), address}) ShowWindow(child, SW_HIDE);
        load_recipients();
        refresh_explorer(window);
        AddClipboardFormatListener(window);
        DragAcceptFiles(window, TRUE);
        SetTimer(window, 1, 125, nullptr);
        update_buttons(window);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        info->ptMinTrackSize.x = 835;
        info->ptMinTrackSize.y = 580;
        return 0;
    }
    case WM_SIZE:
        if (explorer && wparam != SIZE_MINIMIZED) layout(window, LOWORD(lparam), HIWORD(lparam));
        return 0;
    case WM_NOTIFY: {
        const auto* notification = reinterpret_cast<NMHDR*>(lparam);
        if (notification->idFrom == file_view && notification->code == NM_DBLCLK) interact_file(window, false);
        if (notification->idFrom == file_view && notification->code == LVN_BEGINDRAG) {
            const auto index = reinterpret_cast<const NMLISTVIEW*>(lparam)->iItem;
            if (index >= 0 && static_cast<std::size_t>(index) < rows.size() && !rows[index].folder) {
                dragged_row = rows[index];
                SetCapture(window);
                status(phone_view ? L"拖到「接收的文件」，将此文件保存到电脑。" : L"拖到「手机文件」，导入手机授权目录。");
            }
        }
        return 0;
    }
    case WM_DROPFILES: {
        const auto drop = reinterpret_cast<HDROP>(wparam);
        POINT point{};
        DragQueryPoint(drop, &point);
        auto files = dropped_paths(drop, 16);
        DragFinish(drop);
        drop_files(window, std::move(files), point);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (dragged_row) { SetCursor(LoadCursorW(nullptr, IDC_SIZEALL)); return 0; }
        break;
    case WM_LBUTTONUP:
        if (dragged_row) {
            const auto file = *dragged_row;
            dragged_row.reset();
            ReleaseCapture();
            const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (phone_view && over(window, inbox, point)) {
                std::error_code ignored;
                fs::create_directories(receive_path(), ignored);
                remote_explorer(window, false, &file, false);
            } else if (!phone_view && over(window, phone_files, point)) import_files(window, {file.local}, L"root");
            else status(L"没有拖到目标，文件保持原位。");
            return 0;
        }
        break;
    case WM_CAPTURECHANGED: dragged_row.reset(); break;
    case WM_CLIPBOARDUPDATE: capture_clipboard(window); return 0;
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wparam);
        SetTextColor(dc, RGB(23, 32, 51));
        SetBkColor(dc, RGB(241, 244, 249));
        return reinterpret_cast<LRESULT>(surface);
    }
    case WM_TIMER: {
        read_host(window);
        static ULONGLONG next_refresh = 0;
        if (GetTickCount64() >= next_refresh) {
            load_recipients();
            sync_text(window);
            next_refresh = GetTickCount64() + 1200;
        }
        static ULONGLONG next_files = 0;
        if (GetTickCount64() >= next_files && !explorer_pending) {
            if (!phone_view || (process && !selected_recipient().id.empty())) refresh_explorer(window);
            next_files = GetTickCount64() + 4500;
        }
        return 0;
    }
    case WM_DRAWITEM: {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
        if (item.CtlType != ODT_BUTTON) break;
        const bool enabled = !(item.itemState & ODS_DISABLED);
        const bool pressed = item.itemState & ODS_SELECTED;
        const bool primary = item.CtlID == start || item.CtlID == publish;
        const auto background = !enabled ? RGB(229, 235, 245) : primary ? (pressed ? RGB(27, 77, 179) : RGB(38, 95, 211)) : RGB(227, 236, 252);
        FillRect(item.hDC, &item.rcItem, surface);
        const auto fill = CreateSolidBrush(background);
        const auto previous = SelectObject(item.hDC, fill);
        const auto pen = SelectObject(item.hDC, GetStockObject(NULL_PEN));
        RoundRect(item.hDC, item.rcItem.left, item.rcItem.top, item.rcItem.right, item.rcItem.bottom, 16, 16);
        SelectObject(item.hDC, pen);
        SelectObject(item.hDC, previous);
        DeleteObject(fill);
        SetBkMode(item.hDC, TRANSPARENT);
        SetTextColor(item.hDC, !enabled ? RGB(113, 125, 148) : primary ? RGB(255, 255, 255) : RGB(33, 67, 127));
        wchar_t label[64]{};
        GetWindowTextW(item.hwndItem, label, static_cast<int>(std::size(label)));
        auto rectangle = item.rcItem;
        DrawTextW(item.hDC, label, -1, &rectangle, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (item.itemState & ODS_FOCUS) { InflateRect(&rectangle, -3, -3); DrawFocusRect(item.hDC, &rectangle); }
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case start: start_host(window); break;
        case stop: stop_host(window); break;
        case web: if (!url.empty()) open(window, url.c_str()); break;
        case copy_key: if (!key.empty()) copy(window, key); break;
        case inbox: phone_view = false; local_path = receive_path(); refresh_explorer(window); break;
        case outbox: phone_view = false; local_path = share_path(); refresh_explorer(window); break;
        case publish: if (phone_view) choose_import(window); else choose_file(window); break;
        case file_search:
            if (HIWORD(wparam) == EN_CHANGE) display_rows(file_source);
            break;
        case list_mode: {
            const bool use_grid = ListView_GetView(explorer) != LV_VIEW_ICON;
            if (use_grid) {
                SHFILEINFOW icons{};
                const auto images = reinterpret_cast<HIMAGELIST>(SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &icons,
                    sizeof icons, SHGFI_USEFILEATTRIBUTES | SHGFI_LARGEICON | SHGFI_SYSICONINDEX));
                if (images) ListView_SetImageList(explorer, images, LVSIL_NORMAL);
            }
            ListView_SetView(explorer, use_grid ? LV_VIEW_ICON : LV_VIEW_DETAILS);
            SetDlgItemTextW(window, list_mode, use_grid ? L"列表" : L"网格");
            if (use_grid) ListView_Arrange(explorer, LVA_DEFAULT);
            break;
        }
        case allow_import: {
            if (process || shared_directory.empty()) {
                SendDlgItemMessageW(window, allow_import, BM_SETCHECK, share_writable ? BST_CHECKED : BST_UNCHECKED, 0);
                status(L"停止服务后设置电脑共享目录，再开启允许导入。");
                break;
            }
            const bool desired = SendDlgItemMessageW(window, allow_import, BM_GETCHECK, 0, 0) == BST_CHECKED;
            std::ofstream settings_file(directory / "data" / "share-write.txt");
            settings_file << (desired ? "1" : "0");
            settings_file.close();
            if (settings_file) share_writable = desired;
            else SendDlgItemMessageW(window, allow_import, BM_SETCHECK, share_writable ? BST_CHECKED : BST_UNCHECKED, 0);
            status(share_writable ? L"启动后，已配对手机可向共享文件夹新增文件。" : L"电脑共享目录只读。");
            break;
        }
        case phone_files: phone_view = true; phone_path.clear(); display_rows({}); refresh_explorer(window); break;
        case devices:
            if (HIWORD(wparam) == LBN_SELCHANGE) {
                sync_device = wide(selected_recipient().id);
                clipboard_outbound.clear();
                clipboard_file.clear();
                clipboard_revision.clear();
                if (phone_view) { phone_path.clear(); display_rows({}); refresh_explorer(window); }
            }
            break;
        case refresh_files: refresh_explorer(window); break;
        case parent_folder:
            if (phone_view) { if (!phone_path.empty()) phone_path.pop_back(); }
            else if (local_path.has_parent_path()) local_path = local_path.parent_path();
            refresh_explorer(window);
            break;
        case open_file: interact_file(window, false); break;
        case save_file: interact_file(window, true); break;
        case receive_location: choose_directory(window, false); break;
        case share_location: choose_directory(window, true); break;
        case sync_clipboard:
            auto_sync = SendDlgItemMessageW(window, sync_clipboard, BM_GETCHECK, 0, 0) == BST_CHECKED;
            clipboard_outbound.clear();
            clipboard_file.clear();
            clipboard_revision.clear();
            sync_device = wide(selected_recipient().id);
            status(auto_sync ? L"复制的文字会同步至选中的手机，手机端也需开启同步。" : L"自动剪贴板已关闭。");
            break;
        case settings: {
            const auto show = IsWindowVisible(address) ? SW_HIDE : SW_SHOW;
            for (const auto child : {GetDlgItem(window, address_label), address}) ShowWindow(child, show);
            break;
        }
        case usb: {
            if (process) { status(L"请先停止服务，再切换传输方式。"); break; }
            wchar_t original[32]{};
            GetWindowTextW(address, original, static_cast<int>(std::size(original)));
            SetWindowTextW(address, L"127.0.0.1");
            start_host(window);
            SetWindowTextW(address, original);
            break;
        }
        }
        return 0;
    case explorer_message: {
        const std::unique_ptr<ExplorerResult> result(reinterpret_cast<ExplorerResult*>(lparam));
        explorer_pending = false;
        if (!phone_view || result->device != wide(selected_recipient().id)) return 0;
        const auto folder = phone_path.empty() ? L"root" : phone_path.back().first;
        if (result->folder != folder) { refresh_explorer(window); return 0; }
        if (result->listing) {
            if (result->successful) { display_rows(std::move(result->rows)); status(L"手机文件已更新。"); }
            else status(result->message.c_str());
        } else if (!result->open_file.empty()) open(window, result->open_file.c_str());
        else if (!result->text.empty()) SetDlgItemTextW(window, preview_field, result->text.c_str());
        else status(result->message.c_str());
        return 0;
    }
    case clipboard_message: {
        const std::unique_ptr<ClipboardResult> result(reinterpret_cast<ClipboardResult*>(lparam));
        sync_pending = false;
        if (auto_sync && result->device == wide(selected_recipient().id) && result->updated) {
            if (!result->file.empty() && !copy_file_clipboard(window, result->file)) {
                std::error_code ignored;
                fs::remove(result->file, ignored);
                return 0;
            }
            if (result->file.empty()) copy(window, wide(result->text), L"已收到手机剪贴板，可直接粘贴。");
            clipboard_revision = result->revision;
        }
        return 0;
    }
    case import_message: {
        const std::unique_ptr<std::wstring> result(reinterpret_cast<std::wstring*>(lparam));
        import_pending = false;
        status(result->c_str());
        refresh_explorer(window);
        return 0;
    }
    case WM_APP:
        publishing = false;
        status(wparam == 1 ? L"已发布，等待设备接收。" :
               wparam == 2 ? L"发件箱已有同名文件。" : L"无法发布文件，请检查磁盘空间和目录权限。");
        return 0;
    case WM_CLOSE:
        if (publishing) { status(L"文件发布中，复制结束后即可关闭窗口。"); return 0; }
        break;
    case WM_DESTROY:
        RevokeDragDrop(window);
        RemoveClipboardFormatListener(window);
        stop_host(window);
        DeleteObject(title_font);
        DeleteObject(code_font);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) return 1;
    std::array<wchar_t, 32768> path{};
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length == path.size()) return 1;
    directory = fs::path(path.data()).parent_path();
    const auto ole = OleInitialize(nullptr);
    INITCOMMONCONTROLSEX controls{sizeof controls, ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);
    receive_directory = configured_path(L"receive-path.txt");
    shared_directory = configured_path(L"share-path.txt");
    share_writable = configured_path(L"share-write.txt") == L"1";
    WNDCLASSW app{};
    app.hInstance = instance;
    app.lpfnWndProc = window_proc;
    app.lpszClassName = L"LanTransferDesktop";
    app.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    surface = CreateSolidBrush(RGB(241, 244, 249));
    app.hbrBackground = surface;
    if (!RegisterClassW(&app)) return 1;
    constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    RECT rect{0, 0, 1030, 690};
    AdjustWindowRect(&rect, style, FALSE);
    const auto window = CreateWindowW(app.lpszClassName, L"近传 · Windows 主机", style, CW_USEDEFAULT,
        CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    if (SUCCEEDED(ole)) {
        auto* drop = new ExplorerDropTarget(window);
        RegisterDragDrop(window, drop);
        drop->Release();
    }
    ShowWindow(window, show);
    MSG event{};
    while (GetMessageW(&event, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(window, &event)) {
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
    }
    if (SUCCEEDED(ole)) OleUninitialize();
    return static_cast<int>(event.wParam);
}
