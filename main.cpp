// CS2 CFG 单向同步工具
// 构建: MSVC  cl /std:c++17 /utf-8 /EHsc main.cpp
//       MinGW g++ -std=c++17 -O2 -o CS2CfgSync.exe main.cpp -lwinhttp -ladvapi32

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <conio.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "advapi32.lib")
#endif

namespace fs = std::filesystem;

namespace config {
    constexpr uint64_t kSteamId64Base = 76561197960265728ULL;
    constexpr uint64_t kMaxAccountId = 0xFFFFFFFFULL;
    constexpr std::string_view kCs2AppId = "730";
    // 730 目录下参与同步的条目
    constexpr std::string_view kSyncItems[] = {"local", "remote", "remotecache.vdf"};
    constexpr std::wstring_view kAppFolderName = L"CS2CfgSync";
    constexpr std::wstring_view kMainIdFileName = L"main_id";
}

// ---------------------------------------------------------------- 文本与路径

std::string to_utf8(const fs::path& p) {
#if defined(__cpp_char8_t)
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
    return p.u8string();
#endif
}

std::string display_path(const fs::path& p) {
    std::string s = to_utf8(p.lexically_normal());
    std::replace(s.begin(), s.end(), '/', '\\');
    return s;
}

std::wstring timestamp_wstring() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32] = {};
    std::swprintf(buf, std::size(buf), L"%04u%02u%02u_%02u%02u%02u",
                  static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth),
                  static_cast<unsigned>(st.wDay), static_cast<unsigned>(st.wHour),
                  static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond));
    return buf;
}

fs::path make_unique_backup_dir(const fs::path& account_dir) {
    const std::wstring stamp = L"730_backup_" + timestamp_wstring();
    fs::path p = account_dir / stamp;
    std::error_code ec;
    for (int n = 2; fs::exists(p, ec) && n < 100; ++n) {
        p = account_dir / (stamp + L"_" + std::to_wstring(n));
    }
    return p;
}

// 宽字符安全的程序所在目录获取（支持超长路径）
fs::path get_exe_dir() {
    std::vector<wchar_t> buf(MAX_PATH);
    while (true) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return fs::current_path();
        }
        if (len < buf.size() - 1) {
            return fs::path(std::wstring(buf.data(), len)).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
}

// 获取 %LOCALAPPDATA%\CS2CfgSync\main_id 路径
fs::path get_local_appdata_main_id_path() {
    wchar_t* buf = nullptr;
    size_t len = 0;
    if (_wdupenv_s(&buf, &len, L"LOCALAPPDATA") == 0 && buf != nullptr) {
        fs::path p = fs::path(buf) / config::kAppFolderName / config::kMainIdFileName;
        free(buf);
        return p;
    }
    return {};
}

// 只负责读注册表，句柄在函数内统一关闭一次
fs::path query_steam_userdata_from_registry() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ | KEY_WOW64_64KEY, &hKey) != ERROR_SUCCESS) {
        return {};
    }

    wchar_t value[MAX_PATH * 2] = {};
    DWORD byte_len = sizeof(value) - sizeof(wchar_t);
    DWORD type = 0;
    fs::path result;

    if (RegQueryValueExW(hKey, L"SteamPath", nullptr, &type, reinterpret_cast<LPBYTE>(value), &byte_len) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        value[std::min<size_t>(byte_len / sizeof(wchar_t), std::size(value) - 1)] = L'\0';
        if (type == REG_EXPAND_SZ) {
            wchar_t expanded[MAX_PATH * 2] = {};
            const DWORD needed = ExpandEnvironmentStringsW(value, expanded, static_cast<DWORD>(std::size(expanded)));
            if (needed > 0 && needed <= std::size(expanded)) {
                result = fs::path(expanded) / L"userdata";
            }
        } else {
            result = fs::path(value) / L"userdata";
        }
    }

    RegCloseKey(hKey);
    return result;
}

fs::path get_steam_userdata_dir() {
    std::error_code ec;

    const fs::path from_registry = query_steam_userdata_from_registry();
    if (!from_registry.empty() && fs::is_directory(from_registry, ec)) {
        return from_registry;
    }

    const fs::path fallbacks[] = {
        LR"(C:\Program Files (x86)\Steam\userdata)",
        LR"(C:\Program Files\Steam\userdata)",
        LR"(D:\Steam\userdata)",
        LR"(E:\Steam\userdata)"
    };
    for (const auto& p : fallbacks) {
        if (fs::is_directory(p, ec)) return p;
    }
    return fallbacks[0];
}

// ---------------------------------------------------------------- ID 解析

bool to_u64(std::string_view sv, uint64_t& out) {
    if (sv.empty() || sv.size() > 20) return false;
    auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
    return ec == std::errc() && ptr == sv.data() + sv.size();
}

std::string trim_input(std::string_view sv) {
    size_t start = sv.find_first_not_of(" \t\r\n\"'");
    if (start == std::string_view::npos) return "";
    size_t end = sv.find_last_not_of(" \t\r\n\"'/");
    if (end == std::string_view::npos || end < start) return "";
    return std::string(sv.substr(start, end - start + 1));
}

// 取 HTML/XML 响应体，仅接受 HTTP 200
bool http_get_https_200(const std::wstring& path, std::string& body) {
    HINTERNET hSession = WinHttpOpen(L"CS2CfgSync/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;

    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 5000);

    bool ok = false;
    HINTERNET hConnect = WinHttpConnect(hSession, L"steamcommunity.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET hRequest = hConnect ? WinHttpOpenRequest(hConnect, L"GET", path.c_str(), nullptr,
                                                       WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                       WINHTTP_FLAG_SECURE)
                                  : nullptr;

    if (hRequest && WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {
        DWORD status = 0;
        DWORD status_size = sizeof(status);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                                WINHTTP_NO_HEADER_INDEX) && status == 200) {
            DWORD available = 0;
            while (WinHttpQueryDataAvailable(hRequest, &available) && available > 0) {
                std::string chunk(available, '\0');
                DWORD downloaded = 0;
                if (!WinHttpReadData(hRequest, chunk.data(), available, &downloaded) || downloaded == 0) break;
                chunk.resize(downloaded);
                body += chunk;
            }
            ok = true;
        }
    }

    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok;
}

std::string resolve_vanity_via_winhttp(std::string_view vanity_name) {
    for (char c : vanity_name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') {
            return "";
        }
    }

    std::wstring path = L"/id/";
    path.append(vanity_name.begin(), vanity_name.end());
    path += L"/?xml=1";

    std::string response;
    if (!http_get_https_200(path, response)) return "";

    static const std::regex kXmlId64Re(R"(<steamID64>(7656119\d{10})</steamID64>)");
    std::smatch match;
    if (std::regex_search(response, match, kXmlId64Re)) {
        return match[1].str();
    }
    return "";
}

// 纯离线格式解析
std::string parse_local_steamid3(std::string_view raw) {
    std::string input = trim_input(raw);
    if (input.empty()) return "";

    static const std::regex kProfileRe(R"(steamcommunity\.com/profiles/(7656119\d{10}))", std::regex::icase);
    static const std::regex kU1Re(R"(\[?U:1:(\d{1,10})\]?)", std::regex::icase);
    static const std::regex kLegacyRe(R"(STEAM_[0-5]:([01]):(\d{1,10}))", std::regex::icase);
    static const std::regex kDigitsRe(R"(\d{1,17})");

    std::smatch match;

    if (std::regex_search(input, match, kProfileRe)) {
        uint64_t id64 = 0;
        if (to_u64(match[1].str(), id64) && id64 > config::kSteamId64Base) {
            const uint64_t id3 = id64 - config::kSteamId64Base;
            return id3 <= config::kMaxAccountId ? std::to_string(id3) : "";
        }
        return "";
    }

    if (std::regex_match(input, match, kU1Re)) {
        uint64_t id3 = 0;
        if (to_u64(match[1].str(), id3) && id3 > 0 && id3 <= config::kMaxAccountId) {
            return std::to_string(id3);
        }
        return "";
    }

    if (std::regex_match(input, match, kLegacyRe)) {
        uint64_t y = 0, z = 0;
        if (to_u64(match[1].str(), y) && to_u64(match[2].str(), z)) {
            const uint64_t id3 = z * 2 + y;
            if (id3 > 0 && id3 <= config::kMaxAccountId) {
                return std::to_string(id3);
            }
        }
        return "";
    }

    if (std::regex_match(input, kDigitsRe)) {
        uint64_t num = 0;
        if (!to_u64(input, num) || num == 0) return "";
        if (num > config::kSteamId64Base) {
            const uint64_t id3 = num - config::kSteamId64Base;
            return id3 <= config::kMaxAccountId ? std::to_string(id3) : "";
        }
        return num <= config::kMaxAccountId ? std::to_string(num) : "";
    }

    return "";
}

std::string resolve_any_to_steamid3(std::string_view raw, bool verbose = true) {
    std::string local = parse_local_steamid3(raw);
    if (!local.empty()) return local;

    std::string input = trim_input(raw);
    static const std::regex kVanityRe(R"(steamcommunity\.com/id/([A-Za-z0-9_-]+))", std::regex::icase);
    std::smatch match;
    if (std::regex_search(input, match, kVanityRe)) {
        if (verbose) {
            std::cout << "[联网解析] 正在通过 WinHTTP 查询自定义主页 ID...\n";
        }
        std::string id64 = resolve_vanity_via_winhttp(match[1].str());
        if (!id64.empty()) {
            return parse_local_steamid3(id64);
        }
    }
    return "";
}

// ---------------------------------------------------------------- Steam 云存档检测

struct VdfNode {
    std::string key;
    std::string value;
    std::vector<VdfNode> children;
};

class VdfParser {
public:
    explicit VdfParser(std::string_view text) : text_(text) {}

    bool parse(VdfNode& root) {
        root = VdfNode{};
        if (!parse_token(root.key)) return false;
        return parse_object(root, 0);
    }

private:
    void skip_ws() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else if (c == '/' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '/') {
                while (pos_ < text_.size() && text_[pos_] != '\n') ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_token(std::string& out) {
        skip_ws();
        out.clear();
        if (pos_ >= text_.size()) return false;
        if (text_[pos_] == '"') {
            ++pos_;
            while (pos_ < text_.size() && text_[pos_] != '"') {
                if (text_[pos_] == '\\' && pos_ + 1 < text_.size()) {
                    const char esc = text_[pos_ + 1];
                    if (esc == '"' || esc == '\\') {
                        out.push_back(esc);
                        pos_ += 2;
                        continue;
                    }
                }
                out.push_back(text_[pos_++]);
            }
            if (pos_ >= text_.size()) return false;
            ++pos_;
            return true;
        }
        while (pos_ < text_.size() && !std::isspace(static_cast<unsigned char>(text_[pos_])) &&
               text_[pos_] != '{' && text_[pos_] != '}') {
            out.push_back(text_[pos_++]);
        }
        return !out.empty();
    }

    bool parse_object(VdfNode& node, int depth) {
        if (depth > 32) return false;
        skip_ws();
        if (pos_ >= text_.size() || text_[pos_] != '{') return false;
        ++pos_;
        while (true) {
            skip_ws();
            if (pos_ >= text_.size()) return false;
            if (text_[pos_] == '}') {
                ++pos_;
                return true;
            }
            VdfNode child;
            if (!parse_token(child.key)) return false;
            skip_ws();
            if (pos_ < text_.size() && text_[pos_] == '{') {
                if (!parse_object(child, depth + 1)) return false;
            } else if (!parse_token(child.value)) {
                return false;
            }
            node.children.push_back(std::move(child));
        }
    }

    std::string_view text_;
    size_t pos_ = 0;
};

bool key_equals_ci(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

const VdfNode* vdf_child(const VdfNode* node, std::string_view key) {
    if (!node) return nullptr;
    for (const auto& c : node->children) {
        if (key_equals_ci(c.key, key)) return &c;
    }
    return nullptr;
}

const VdfNode* vdf_path(const VdfNode* node, std::initializer_list<std::string_view> keys) {
    for (std::string_view k : keys) node = vdf_child(node, k);
    return node;
}

bool read_whole_file(const fs::path& p, std::string& out) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return false;
    out.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    return !ifs.bad();
}

enum class CloudState { Disabled, Enabled, Unknown };

struct CloudCheck {
    CloudState state = CloudState::Unknown;
    std::string evidence;
};

// 只读取 Steam 自己的配置文件，不做任何写入
CloudCheck detect_steam_cloud(const fs::path& userdata_dir, const std::string& account_id) {
    CloudCheck result;
    const fs::path account_dir = userdata_dir / account_id;

    // 逐游戏的云存档开关存在漫游配置 sharedconfig.vdf 里，优先以它为准：
    // UserRoamingConfigStore/Software/Valve/Steam/apps/<appid>/cloudenabled
    {
        std::string text;
        if (read_whole_file(account_dir / "7" / "remote" / "sharedconfig.vdf", text)) {
            VdfNode root;
            VdfParser parser(text);
            if (parser.parse(root)) {
                const VdfNode* app = vdf_path(&root, {"Software", "Valve", "Steam", "apps", config::kCs2AppId});
                if (const VdfNode* flag = vdf_child(app, "cloudenabled")) {
                    const bool off = flag->value == "0" || key_equals_ci(flag->value, "false");
                    const bool on = flag->value == "1" || key_equals_ci(flag->value, "true");
                    if (off || on) {
                        result.state = off ? CloudState::Disabled : CloudState::Enabled;
                        result.evidence = "sharedconfig.vdf: apps -> " + std::string(config::kCs2AppId) +
                                          " -> cloudenabled = \"" + flag->value + "\"";
                        return result;
                    }
                }
            }
        }
    }

    std::string text;
    if (read_whole_file(account_dir / "config" / "localconfig.vdf", text)) {
        VdfNode root;
        VdfParser parser(text);
        if (parser.parse(root)) {
            const VdfNode* app = vdf_path(&root, {"Software", "Valve", "Steam", "apps", config::kCs2AppId});
            const VdfNode* cloud = vdf_child(app, "cloud");
            if (const VdfNode* enabled = vdf_child(cloud, "enabled")) {
                result.state = enabled->value == "0" ? CloudState::Disabled : CloudState::Enabled;
                result.evidence = "localconfig.vdf: apps -> " + std::string(config::kCs2AppId) +
                                  " -> cloud -> enabled = \"" + enabled->value + "\"";
                return result;
            }
            if (const VdfNode* sync_state = vdf_child(cloud, "last_sync_state")) {
                result.state = CloudState::Enabled;
                result.evidence = "localconfig.vdf: apps -> " + std::string(config::kCs2AppId) +
                                  " -> cloud -> last_sync_state = \"" + sync_state->value + "\"";
                return result;
            }
        }
    }

    std::error_code ec;
    const fs::path remote_cache = account_dir / config::kCs2AppId / "remotecache.vdf";
    const uintmax_t cache_size = fs::file_size(remote_cache, ec);
    if (!ec && cache_size > 0) {
        result.state = CloudState::Enabled;
        result.evidence = "存在云同步缓存 " + display_path(remote_cache) + " (" + std::to_string(cache_size) + " 字节)";
        return result;
    }

    return result;
}

// ---------------------------------------------------------------- main_id 存档

std::string read_id_from_file(const fs::path& file_path) {
    std::ifstream ifs(file_path);
    if (!ifs.is_open()) return "";
    std::string line;
    if (!std::getline(ifs, line)) return "";
    return parse_local_steamid3(line);
}

bool write_id_to_file(const fs::path& file_path, std::string_view id3) {
    std::error_code ec;
    if (file_path.has_parent_path()) {
        fs::create_directories(file_path.parent_path(), ec);
    }
    std::ofstream ofs(file_path, std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs << id3 << '\n';
    ofs.flush();
    return ofs.good();
}

// 优先读取 %LOCALAPPDATA%\CS2CfgSync\main_id，不存在则兼容读取同目录 main_id
std::string load_main_id_prefer_appdata() {
    std::error_code ec;
    fs::path appdata_file = get_local_appdata_main_id_path();
    if (!appdata_file.empty() && fs::is_regular_file(appdata_file, ec)) {
        std::string id = read_id_from_file(appdata_file);
        if (!id.empty()) return id;
    }

    fs::path exe_file = get_exe_dir() / config::kMainIdFileName;
    if (fs::is_regular_file(exe_file, ec)) {
        return read_id_from_file(exe_file);
    }
    return "";
}

// 优先写入 %LOCALAPPDATA%\CS2CfgSync\main_id，失败时回退到同目录 main_id
bool save_main_id_prefer_appdata(std::string_view id3, fs::path& actual_saved_path) {
    fs::path appdata_file = get_local_appdata_main_id_path();
    if (!appdata_file.empty() && write_id_to_file(appdata_file, id3)) {
        actual_saved_path = appdata_file;
        return true;
    }

    fs::path exe_file = get_exe_dir() / config::kMainIdFileName;
    if (write_id_to_file(exe_file, id3)) {
        actual_saved_path = exe_file;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- 控制台交互

bool is_valid_utf8(std::string_view s) {
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t extra = 0;
        if (c < 0x80) extra = 0;
        else if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        else return false;
        if (i + extra >= s.size()) return false;
        for (size_t k = 1; k <= extra; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += extra + 1;
    }
    return true;
}

// 字面量可能是 UTF-8（/utf-8 或 g++ 默认），也可能是系统代码页（MSVC 默认 936），
// 用一段中文探针判断，避免输出乱码。
void init_console_encoding() {
    const UINT cp = is_valid_utf8("同步") ? CP_UTF8 : GetACP();
    SetConsoleOutputCP(cp);
    SetConsoleCP(cp);
}

void print_usage() {
    std::cout <<
        "用法:\n"
        "  CS2CfgSync.exe                                  交互模式\n"
        "  CS2CfgSync.exe --src <ID> --dst <ID> [选项]     命令行模式（不询问、不暂停）\n"
        "\n"
        "选项:\n"
        "  --src <ID>    源大号（支持 SteamID / SteamID64 / SteamID3 / Profile 链接）\n"
        "  --dst <ID>    目标小号（格式同上）\n"
        "  --merge       合并模式：保留小号独有的文件，只覆盖同名文件（默认是严格镜像）\n"
        "  --dry-run     只统计并打印将要执行的操作，不修改任何文件\n"
        "  --ignore-cloud  跳过 Steam 云存档检测（默认检测到云存档开启时需 10 秒内输入 y 才继续）\n"
        "  --help, -h    显示本帮助\n";
}

// stdin 被重定向时 _getch() 会一直等真实按键，这里跳过等待
bool stdin_is_console() {
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
}

void wait_key_exit(bool interactive) {
    if (!interactive || !stdin_is_console()) return;
    std::cout << "\n按任意键退出...";
    std::cout.flush();
    _getch();
    std::cout << "\n";
}

enum class TimeoutAnswer { Yes, Declined, Timeout };

// 超时等待 stdin 可读：管道用 PeekNamedPipe 轮询（匿名管道的 WaitForSingleObject 会立即返回），
// 磁盘文件则看是否还有未读字节；EOF 一律按"无输入"处理
bool wait_stdin_data(DWORD timeout_ms) {
    const HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn == nullptr || hIn == INVALID_HANDLE_VALUE) return false;
    const DWORD type = GetFileType(hIn);
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;

    for (;;) {
        if (type == FILE_TYPE_PIPE) {
            DWORD available = 0;
            if (!PeekNamedPipe(hIn, nullptr, 0, nullptr, &available, nullptr)) return false;
            if (available > 0) return true;
        } else if (type == FILE_TYPE_DISK) {
            LARGE_INTEGER size{}, pos{};
            if (!GetFileSizeEx(hIn, &size) || !SetFilePointerEx(hIn, {}, &pos, FILE_CURRENT)) return false;
            return size.QuadPart > pos.QuadPart;
        } else {
            return false;
        }
        if (GetTickCount64() >= deadline) return false;
        Sleep(30);
    }
}

// 限时确认：只有输入 y 才继续；输入其它内容立即取消；超时无输入自动取消
TimeoutAnswer confirm_cloud_override(int seconds) {
    const std::string head = "[确认] 检测到小号云存档开启，输入 y 开始同步，否则取消（";
    std::cout << "\n" << head << seconds << " 秒）: ";
    std::cout.flush();

    if (stdin_is_console()) {
        const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000;
        int shown = seconds;
        for (;;) {
            if (_kbhit()) {
                const int c = _getch();
                if (c == 0 || c == 0xE0) {  // 方向键等功能键的前导字节
                    _getch();
                    continue;
                }
                FlushConsoleInputBuffer(GetStdHandle(STD_INPUT_HANDLE));  // 丢掉残留的回车，避免影响后续提示
                std::cout << "\n";
                return (c == 'y' || c == 'Y') ? TimeoutAnswer::Yes : TimeoutAnswer::Declined;
            }
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) {
                std::cout << "\n";
                return TimeoutAnswer::Timeout;
            }
            const int left = static_cast<int>((deadline - now + 999) / 1000);
            if (left != shown) {
                shown = left;
                std::cout << "\r" << head << left << " 秒）:  ";
                std::cout.flush();
            }
            Sleep(30);
        }
    }

    // 非控制台输入（管道/重定向）：等一行，同样限时
    // std::cin 可能已经把数据预读进缓冲，这时管道里看不到字节，先查缓冲区
    const bool ready = std::cin.rdbuf()->in_avail() > 0 ||
                       wait_stdin_data(static_cast<DWORD>(seconds) * 1000);
    if (!ready) {
        std::cout << "\n";
        return TimeoutAnswer::Timeout;
    }
    std::string line;
    if (!std::getline(std::cin, line)) {
        std::cout << "\n";
        return TimeoutAnswer::Timeout;
    }
    const size_t first = line.find_first_not_of(" \t\r\n");
    const bool yes = first != std::string::npos && (line[first] == 'y' || line[first] == 'Y');
    return yes ? TimeoutAnswer::Yes : TimeoutAnswer::Declined;
}

enum class InputStatus { Ok, Empty, Eof };

InputStatus read_line_safe(const std::string& prompt, std::string& out) {
    std::cout << prompt;
    std::cout.flush();
    if (!std::getline(std::cin, out)) {
        return InputStatus::Eof;
    }
    if (out.find_first_not_of(" \t\r\n") == std::string::npos) {
        return InputStatus::Empty;
    }
    return InputStatus::Ok;
}

enum class PromptResult { Ok, Aborted };

bool has_cs2_data(const fs::path& userdata_dir, const std::string& id3) {
    std::error_code ec;
    return fs::is_directory(userdata_dir / id3 / config::kCs2AppId, ec);
}

PromptResult prompt_main_id(const fs::path& userdata_dir, const std::string& saved_id, std::string& out_id) {
    const bool has_saved = !saved_id.empty();
    while (true) {
        std::string raw;
        const InputStatus st = read_line_safe(
            has_saved
                ? "当前默认大号: [" + saved_id + "]\n直接回车使用默认大号，或输入新 ID/链接 覆写:\n> "
                : "[初始化] 未检测到有效 main_id，请输入源大号\n(支持 SteamID / SteamID64 / SteamID3 / Profile 链接):\n> ",
            raw);

        if (st == InputStatus::Eof) return PromptResult::Aborted;
        if (st == InputStatus::Empty) {
            if (has_saved) {
                out_id = saved_id;
                return PromptResult::Ok;
            }
            continue;
        }

        std::string parsed = resolve_any_to_steamid3(raw);
        if (parsed.empty()) {
            std::cerr << "[错误] 无法识别该格式，请重新输入。\n\n";
            continue;
        }
        if (!has_cs2_data(userdata_dir, parsed)) {
            std::cerr << "[错误] 本地找不到该大号 (" << parsed << ") 的 CS2 数据目录，未采用。\n\n";
            continue;
        }

        out_id = parsed;
        fs::path saved_path;
        if (save_main_id_prefer_appdata(out_id, saved_path)) {
            std::cout << (has_saved ? "[已更新] 新的默认大号 (" : "[已保存] 默认大号 (") << out_id
                      << ") 已写入: " << display_path(saved_path) << "\n\n";
        } else {
            std::cerr << "[警告] %LOCALAPPDATA% 与程序同目录均无法写入 main_id，仅在本次运行生效。\n\n";
        }
        return PromptResult::Ok;
    }
}

// ---------------------------------------------------------------- 命令行与主流程

struct Options {
    std::string src;
    std::string dst;
    bool merge = false;
    bool dry_run = false;
    bool ignore_cloud = false;
    bool help = false;
};

bool parse_args(int argc, char* argv[], Options& opt) {
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        auto take_value = [&](const char* name, std::string& out) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "[错误] 参数 " << name << " 缺少参数值。\n\n";
                return false;
            }
            out = argv[++i];
            return true;
        };

        if (arg == "--src") {
            if (!take_value("--src", opt.src)) return false;
        } else if (arg == "--dst") {
            if (!take_value("--dst", opt.dst)) return false;
        } else if (arg == "--merge") {
            opt.merge = true;
        } else if (arg == "--dry-run") {
            opt.dry_run = true;
        } else if (arg == "--ignore-cloud") {
            opt.ignore_cloud = true;
        } else if (arg == "--help" || arg == "-h") {
            opt.help = true;
        } else {
            std::cerr << "[错误] 未知参数: " << arg << "\n\n";
            return false;
        }
    }

    if (opt.src.empty() != opt.dst.empty()) {
        std::cerr << "[错误] --src 与 --dst 必须同时提供（都不提供则进入交互模式）。\n\n";
        return false;
    }
    return true;
}

bool count_regular_files(const fs::path& dir, size_t& count, std::error_code& ec) {
    count = 0;
    ec.clear();
    fs::recursive_directory_iterator it(dir, ec);
    const fs::recursive_directory_iterator end;
    while (!ec && it != end) {
        std::error_code entry_ec;
        if (it->is_regular_file(entry_ec)) ++count;
        it.increment(ec);
    }
    return !ec;
}

// 730 目录下实际存在、需要同步的条目名
std::vector<std::string> collect_sync_item_names(const fs::path& app_dir) {
    std::vector<std::string> names;
    for (std::string_view name : config::kSyncItems) {
        std::error_code ec;
        if (fs::exists(app_dir / name, ec)) names.emplace_back(name);
    }
    return names;
}

size_t count_files_of_items(const fs::path& app_dir, const std::vector<std::string>& names, std::error_code& ec) {
    size_t total = 0;
    for (const auto& name : names) {
        const fs::path p = app_dir / name;
        std::error_code item_ec;
        if (fs::is_directory(p, item_ec)) {
            size_t n = 0;
            if (!count_regular_files(p, n, item_ec)) {
                ec = item_ec;
                return total;
            }
            total += n;
        } else if (fs::is_regular_file(p, item_ec)) {
            ++total;
        }
    }
    return total;
}

std::string join_names(const std::vector<std::string>& names) {
    std::string s;
    for (const auto& n : names) {
        if (!s.empty()) s += "、";
        s += n;
    }
    return s.empty() ? "（无）" : s;
}

int main(int argc, char* argv[]) {
    std::ios::sync_with_stdio(false);  // 让 std::cin 自己缓冲，限时确认才能看到已读入的数据
    init_console_encoding();

    Options opt;
    if (!parse_args(argc, argv, opt)) {
        print_usage();
        return 1;
    }
    if (opt.help) {
        print_usage();
        return 0;
    }

    const bool cli_mode = !opt.src.empty();
    const bool interactive = !cli_mode;  // 交互模式才需要按任意键退出
    const fs::path userdata_dir = get_steam_userdata_dir();

    std::cout << "========================================================\n";
    std::cout << "  CS2 CFG 单向同步工具 (" << (opt.merge ? "合并模式" : "严格镜像模式")
              << (opt.dry_run ? " / 试运行" : "") << ")\n";
    std::cout << "  Steam 目录: " << display_path(userdata_dir) << "\n";
    std::cout << "========================================================\n\n";

    std::error_code ec;

    // 1. 确定源大号
    std::string main_id;
    if (cli_mode) {
        main_id = resolve_any_to_steamid3(opt.src, false);
        if (main_id.empty()) {
            std::cerr << "[错误] 命令行 --src 参数无法识别: " << opt.src << "\n";
            return 1;
        }
    } else if (prompt_main_id(userdata_dir, load_main_id_prefer_appdata(), main_id) != PromptResult::Ok) {
        std::cerr << "\n[中止] 未获取到源大号。\n";
        return 1;
    }

    const fs::path src_app = userdata_dir / main_id / config::kCs2AppId;
    if (!fs::is_directory(src_app, ec)) {
        std::cerr << "[错误] 源大号 (" << main_id << ") 的 CS2 目录不存在: " << display_path(src_app) << "\n";
        wait_key_exit(interactive);
        return 1;
    }
    std::cout << "[源账号] 大号 SteamID3: " << main_id << "\n";

    // 2. 确定目标小号
    std::string smurf_id;
    if (cli_mode) {
        smurf_id = resolve_any_to_steamid3(opt.dst, false);
        if (smurf_id.empty()) {
            std::cerr << "[错误] 命令行 --dst 参数无法识别: " << opt.dst << "\n";
            return 1;
        }
    } else {
        while (true) {
            std::string raw;
            const InputStatus st = read_line_safe(
                "请输入目标小号 (支持 SteamID / SteamID64 / SteamID3 / Profile 链接):\n> ", raw);
            if (st == InputStatus::Eof) return 1;
            if (st == InputStatus::Empty) continue;
            smurf_id = resolve_any_to_steamid3(raw);
            if (!smurf_id.empty()) break;
            std::cerr << "[错误] 无法识别小号输入格式，请重新输入。\n\n";
        }
    }
    std::cout << "[目标账号] 小号 SteamID3: " << smurf_id << "\n";

    if (smurf_id == main_id) {
        std::cerr << "[错误] 目标小号不能与源大号 (" << main_id << ") 相同！\n";
        wait_key_exit(interactive);
        return 1;
    }

    const fs::path dst_account_dir = userdata_dir / smurf_id;
    const fs::path dst_app = dst_account_dir / config::kCs2AppId;
    if (!fs::is_directory(dst_app, ec)) {
        std::cerr << "[错误] 本地找不到该小号的 CS2 目录: " << display_path(dst_app)
                  << "\n       请先在本机登录该小号并启动过一次 CS2。\n";
        wait_key_exit(interactive);
        return 1;
    }

    // 只读检测小号的 Steam 云存档开关，不修改任何 Steam 配置
    if (!opt.ignore_cloud) {
        const CloudCheck cloud = detect_steam_cloud(userdata_dir, smurf_id);
        if (cloud.state == CloudState::Enabled) {
            std::cerr << "[警告] 小号 (" << smurf_id << ") 的 Steam 云存档处于开启状态。\n"
                      << "       检测依据: " << cloud.evidence << "\n"
                      << "       云同步可能把刚同步过去的配置覆盖回去，建议先在 Steam 中关闭：\n"
                      << "       库 → 右键 Counter-Strike 2 → 属性 → 通用 → 取消勾选「将游戏存档保存在 Steam 云中」\n";

            const TimeoutAnswer answer = confirm_cloud_override(10);
            if (answer != TimeoutAnswer::Yes) {
                std::cerr << (answer == TimeoutAnswer::Timeout
                                  ? "[取消同步] 等待超时，已自动取消同步，未改动任何文件。\n"
                                  : "[取消同步] 未输入 y，已取消同步，未改动任何文件。\n");
                wait_key_exit(interactive);
                return 1;
            }
            std::cout << "[继续] 已确认在云存档开启的情况下继续同步。\n";
        } else if (cloud.state == CloudState::Unknown) {
            std::cout << "[云存档] 未检测到该小号的云同步记录，视为未开启。\n";
        } else {
            std::cout << "[云存档] 小号云存档已关闭（" << cloud.evidence << "）\n";
        }
    }

    // 3. 预览
    const std::vector<std::string> sync_items = collect_sync_item_names(src_app);
    if (sync_items.empty()) {
        std::cerr << "[错误] 源大号 (" << main_id << ") 的 730 目录下没有可同步的内容"
                  << "（local / remote / remotecache.vdf）。\n";
        wait_key_exit(interactive);
        return 1;
    }

    std::error_code count_ec;
    const size_t src_files = count_files_of_items(src_app, sync_items, count_ec);
    if (count_ec) {
        std::cerr << "[错误] 统计源目录失败: " << count_ec.message() << "\n";
        wait_key_exit(interactive);
        return 1;
    }

    const bool dst_app_exists = fs::is_directory(dst_app, ec);
    size_t dst_files = 0;
    if (dst_app_exists) {
        std::vector<std::string> dst_items;
        for (const auto& name : sync_items) {
            if (fs::exists(dst_app / name, ec)) dst_items.push_back(name);
        }
        dst_files = count_files_of_items(dst_app, dst_items, count_ec);
        if (count_ec) {
            std::cerr << "[错误] 统计目标目录失败: " << count_ec.message() << "\n";
            wait_key_exit(interactive);
            return 1;
        }
    }

    const fs::path backup_dir = dst_app_exists ? make_unique_backup_dir(dst_account_dir) : fs::path();

    std::cout << "[范围] 730 目录下的: " << join_names(sync_items) << "\n";
    std::cout << "[预览] 源 " << src_files << " 个文件 → 小号现有 " << dst_files << " 个文件\n";
    if (dst_app_exists) {
        std::cout << "[备份] 小号现有 730 目录将备份到: " << display_path(backup_dir) << "\n";
    }
    if (opt.merge) {
        std::cout << "[模式] 合并：只覆盖同名文件，小号独有的文件保留\n";
    } else {
        std::cout << "[模式] 严格镜像：小号 730 目录会被整体替换（旧目录进入备份）\n";
    }

    if (opt.dry_run) {
        std::cout << "\n[试运行] 未修改任何文件。\n";
        wait_key_exit(interactive);
        return 0;
    }

    if (interactive) {
        std::string answer;
        const InputStatus st = read_line_safe("\n确认执行同步？输入 y 继续，其它输入取消: ", answer);
        if (st != InputStatus::Ok || (answer != "y" && answer != "Y")) {
            std::cout << "[已取消] 未修改任何文件。\n";
            wait_key_exit(interactive);
            return 0;
        }
        std::cout << "\n";
    }

    // 4. 备份现有数据：镜像模式用改名（零拷贝），合并模式用复制
    bool dst_moved_to_backup = false;
    if (dst_app_exists) {
        if (opt.merge) {
            fs::copy(dst_app, backup_dir, fs::copy_options::recursive, ec);
            if (ec) {
                std::cerr << "[失败] 备份小号旧数据失败: " << ec.message() << "\n已中止，未修改任何文件。\n";
                wait_key_exit(interactive);
                return 1;
            }
        } else {
            fs::rename(dst_app, backup_dir, ec);
            if (ec) {
                std::cerr << "[失败] 无法把旧数据移入备份（可能正被游戏占用。若游戏未运行，请尝试使用管理员权限运行本程序）: " << ec.message() << "\n已中止，未修改任何文件。\n";
                wait_key_exit(interactive);
                return 1;
            }
            dst_moved_to_backup = true;
        }
    }

    // 5. 复制
    auto restore_backup = [&]() {
        if (!dst_moved_to_backup) return;
        std::error_code rollback_ec;
        fs::remove_all(dst_app, rollback_ec);
        rollback_ec.clear();
        fs::rename(backup_dir, dst_app, rollback_ec);
        if (!rollback_ec) {
            std::cerr << "[已回滚] 小号 730 目录已还原为同步前的状态。\n";
        } else {
            std::cerr << "[警告] 自动回滚失败: " << rollback_ec.message()
                      << "\n        旧数据仍在: " << display_path(backup_dir)
                      << "\n        请手动复制回来。\n";
        }
    };

    std::error_code mkdir_ec;
    fs::create_directories(dst_app, mkdir_ec);
    if (mkdir_ec || !fs::is_directory(dst_app, ec)) {
        std::cerr << "[失败] 无法创建目标目录: " << (mkdir_ec ? mkdir_ec.message() : "未知目录错误") << "\n";
        restore_backup();
        wait_key_exit(interactive);
        return 1;
    }

    std::error_code copy_ec;
    for (const auto& name : sync_items) {
        fs::copy(src_app / name, dst_app / name,
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing, copy_ec);
        if (copy_ec) break;
    }
    if (copy_ec) {
        std::cerr << "[失败] 复制过程中出错: " << copy_ec.message() << "\n";
        if (dst_moved_to_backup) {
            restore_backup();
        } else if (dst_app_exists) {
            std::cerr << "[提示] 部分文件可能已被覆盖，同步前的备份在: " << display_path(backup_dir) << "\n";
        }
        wait_key_exit(interactive);
        return 1;
    }

    std::cout << "[完成] 已将大号 (" << main_id << ") 的 " << src_files
              << " 个文件（" << join_names(sync_items) << "）单向同步至小号 (" << smurf_id << ")！\n";
    if (!backup_dir.empty()) {
        std::cout << "[备份] 同步前的小号 730 目录保留在: " << display_path(backup_dir)
                  << "（确认无误后可自行删除）\n";
    }
    wait_key_exit(interactive);
    return 0;
}
