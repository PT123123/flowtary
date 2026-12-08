// =====================================================================
// everything_client.cpp — Everything 的按需窗口入口（无 SDK、无 DLL 依赖）。
//
// 2026-12-09：自建索引（rs-search 管道 / GoZ 快照）成为唯一自动后端后，
// Flowtary 不再加载 Everything64.dll、不再把 Everything 当查询后端。
// 保留的只有两件事：
//   · 识别本机是否装了 Everything.exe，决定是否显示「用 Everything 搜索」动作行；
//   · 用户按动作行时用 `Everything.exe -s <词>` 打开它自己的窗口。
// 这样不再需要用户会话里常驻一个 300 MB 级的 Everything 客户端。
// =====================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include "everything_client.h"

#include <string>
#include <vector>

namespace df {
namespace {

// Everything 搜索语法里这些字符有语义，用户词里出现时加引号当字面量。
// 引号内的空格是 AND（Everything 默认），与 d/f 的 SplitQueryWords 一致。
std::wstring QuoteTerm(const std::wstring& word) {
    if (word.find_first_of(L" \t\"!|<>") == std::wstring::npos) return word;
    std::wstring out = L"\"";
    for (wchar_t c : word) {
        if (c == L'"') out += L'\\';
        out += c;
    }
    out += L'"';
    return out;
}

// 只用于 `-s` 窗口文本：folder:/file: 过滤和 ! 排除都是 Everything 自己的语法。
std::wstring BuildSearch(const Query& q, bool pathMode) {
    std::wstring s;
    if (!q.isFile) s += L"folder: ";
    else s += L"file: ";
    for (size_t i = 0; i < q.words.size(); ++i) {
        if (i) s += L' ';
        s += QuoteTerm(q.words[i]);
    }
    (void)pathMode;   // Everything 默认就匹配完整路径；窗口里无需额外开关
    for (const auto& e : q.excludes) {
        if (e.empty()) continue;
        if (!s.empty()) s += L' ';
        s += L"!";
        s += QuoteTerm(e);
    }
    return s;
}

std::wstring RegistryInstallDir(HKEY root, const wchar_t* subKey) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &h) != ERROR_SUCCESS) return {};
    wchar_t buf[2048]{};
    DWORD len = (DWORD)sizeof(buf);
    std::wstring dir;
    if (RegQueryValueExW(h, L"InstallLocation", nullptr, nullptr, (BYTE*)buf, &len) == ERROR_SUCCESS) {
        dir.assign(buf, len / sizeof(wchar_t));
        while (!dir.empty() && dir.back() == L'\0') dir.pop_back();
    }
    RegCloseKey(h);
    return dir;
}

std::wstring EverythingExePath() {
    const wchar_t* uninstallKeys[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Everything",
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Everything 1.5a",
    };
    std::vector<std::wstring> dirs;
    for (auto* key : uninstallKeys) {
        for (HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) {
            std::wstring d = RegistryInstallDir(root, key);
            if (!d.empty()) dirs.push_back(std::move(d));
        }
    }
    wchar_t buf[2048]{};
    if (ExpandEnvironmentStringsW(L"%ProgramFiles%\\Everything", buf, (DWORD)std::size(buf))) dirs.emplace_back(buf);
    if (ExpandEnvironmentStringsW(L"%ProgramFiles(x86)%\\Everything", buf, (DWORD)std::size(buf))) dirs.emplace_back(buf);
    dirs.emplace_back(L"C:\\Program Files\\Everything");
    dirs.emplace_back(L"C:\\Program Files (x86)\\Everything");
    for (const auto& d : dirs) {
        if (d.empty()) continue;
        std::wstring exe = d + L"\\Everything.exe";
        if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES) return exe;
    }
    if (SearchPathW(nullptr, L"Everything.exe", nullptr, (DWORD)std::size(buf), buf, nullptr)) return buf;
    return {};
}

} // namespace

std::wstring EverythingSearchText(const Query& q, bool pathMode) {
    return BuildSearch(q, pathMode);
}

bool EverythingInstalled() {
    return !EverythingExePath().empty();
}

bool LaunchEverythingSearch(const std::wstring& text) {
    const std::wstring exe = EverythingExePath();
    if (exe.empty()) return false;
    std::wstring escaped;
    escaped.reserve(text.size() + 8);
    for (wchar_t c : text) {
        if (c == L'"') escaped += L"\"\"\"";   // Everything 用三个引号表示一个字面量引号
        else escaped += c;
    }
    const std::wstring args = L"-s \"" + escaped + L"\"";
    HINSTANCE h = ShellExecuteW(nullptr, L"open", exe.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
    return (INT_PTR)h > 32;
}

} // namespace df
