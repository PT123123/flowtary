// =====================================================================
// everything_client.cpp — Everything 1.4 SDK (Everything64.dll) 查询封装。
//
// 为什么不直接链接：SDK DLL 不一定随包分发，且只在用户装了 Everything 时才可用；
// 动态加载 + 导出表检查让「没装 Everything」变成一次干净的不可用，而不是启动崩溃。
//
// 全局状态：SDK 的 SetSearch/Query/GetNumResults 都是无 query 参数的全局函数，
// 必须在同一线程串行调用。DfWsWorker 已是单工作线程，Available() 探测也在该线程之前，
// 但保险起见仍用 mutex 覆盖所有 SDK 调用。
// =====================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include "everything_client.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace df {
namespace {

// SDK 导出函数类型（Everything.h 1.4.1）
using SetSearchWFn = void(__stdcall*)(const wchar_t*);
using SetMaxFn = void(__stdcall*)(DWORD);
using SetSortFn = void(__stdcall*)(DWORD);
using SetRequestFlagsFn = void(__stdcall*)(DWORD);
using SetMatchPathFn = void(__stdcall*)(BOOL);
using QueryWFn = BOOL(__stdcall*)(BOOL);
using GetLastErrorFn = DWORD(__stdcall*)();
using GetNumResultsFn = DWORD(__stdcall*)();
using IsFolderResultFn = BOOL(__stdcall*)(DWORD);
using GetFullPathNameWFn = DWORD(__stdcall*)(DWORD, wchar_t*, DWORD);
using ResetFn = void(__stdcall*)();

struct Api {
    HMODULE dll = nullptr;
    SetSearchWFn setSearch = nullptr;
    SetMaxFn setMax = nullptr;
    SetSortFn setSort = nullptr;
    SetRequestFlagsFn setReqFlags = nullptr;
    SetMatchPathFn setMatchPath = nullptr;
    QueryWFn query = nullptr;
    GetLastErrorFn getError = nullptr;
    GetNumResultsFn numResults = nullptr;
    IsFolderResultFn isFolder = nullptr;
    GetFullPathNameWFn fullPath = nullptr;
    ResetFn reset = nullptr;
    bool tried = false;

    bool ready() const {
        return dll && setSearch && setMax && setSort && setReqFlags && setMatchPath &&
               query && getError && numResults && isFolder && fullPath && reset;
    }
};

std::mutex g_apiMu;
Api g_api;

std::wstring ModuleDir() {
    wchar_t buf[32768]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    if (!n || n >= std::size(buf)) return {};
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash);
}

// Everything 1.4 把 SDK DLL 随 SDK 单独分发，安装目录里通常没有；
// 我们随 Flowtary 一起带 Everything64.dll（module dir 优先），安装目录作为兼容回退。
bool LoadApiLocked() {
    if (g_api.tried) return g_api.ready();
    g_api.tried = true;

    const std::wstring dir = ModuleDir();
    const std::wstring candidates[] = {
        dir.empty() ? std::wstring() : dir + L"\\Everything64.dll",
        L"C:\\Program Files\\Everything\\Everything64.dll",
        L"C:\\Program Files (x86)\\Everything\\Everything64.dll",
    };
    for (const auto& path : candidates) {
        if (path.empty()) continue;
        HMODULE h = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!h) continue;
        g_api.dll = h;
        break;
    }
    if (!g_api.dll) return false;

    g_api.setSearch = (SetSearchWFn)GetProcAddress(g_api.dll, "Everything_SetSearchW");
    g_api.setMax = (SetMaxFn)GetProcAddress(g_api.dll, "Everything_SetMax");
    g_api.setSort = (SetSortFn)GetProcAddress(g_api.dll, "Everything_SetSort");
    g_api.setReqFlags = (SetRequestFlagsFn)GetProcAddress(g_api.dll, "Everything_SetRequestFlags");
    g_api.setMatchPath = (SetMatchPathFn)GetProcAddress(g_api.dll, "Everything_SetMatchPath");
    g_api.query = (QueryWFn)GetProcAddress(g_api.dll, "Everything_QueryW");
    g_api.getError = (GetLastErrorFn)GetProcAddress(g_api.dll, "Everything_GetLastError");
    g_api.numResults = (GetNumResultsFn)GetProcAddress(g_api.dll, "Everything_GetNumResults");
    g_api.isFolder = (IsFolderResultFn)GetProcAddress(g_api.dll, "Everything_IsFolderResult");
    g_api.fullPath = (GetFullPathNameWFn)GetProcAddress(g_api.dll, "Everything_GetResultFullPathNameW");
    g_api.reset = (ResetFn)GetProcAddress(g_api.dll, "Everything_Reset");
    return g_api.ready();
}

constexpr DWORD kReqFileName = 0x00000001;
constexpr DWORD kReqPath = 0x00000002;
constexpr DWORD kReqFullPath = 0x00000004;
constexpr DWORD kSortPathAscending = 3;
constexpr int kMaxResults = 200;   // 一次索取上限：MakeDfRow 过滤 + UI 只展示前 10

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

std::wstring BuildSearch(const Query& q, bool pathMode) {
    std::wstring s;
    if (!q.isFile) s += L"folder: ";
    for (size_t i = 0; i < q.words.size(); ++i) {
        if (i) s += L' ';
        s += QuoteTerm(q.words[i]);
    }
    // pathMode：用户词本身含 \ 或 /，Everything 默认就在整条路径上匹配，
    // 这里再开 matchPath 让分散在路径各层的词也能命中。
    (void)pathMode;
    for (const auto& e : q.excludes) {
        if (e.empty()) continue;
        if (!s.empty()) s += L' ';
        s += L"!";
        s += QuoteTerm(e);
    }
    return s;
}

} // namespace

bool EverythingAvailable() {
    std::lock_guard<std::mutex> lk(g_apiMu);
    if (!LoadApiLocked()) return false;
    // SDK 报错 7 = INVALIDCALL：Everything 客户端 IPC 窗口不在当前会话。
    // 用一次最小查询探活（不返回实际结果，只是让 SDK 走完 IPC 往返）。
    g_api.reset();
    g_api.setMax(1);
    g_api.setSort(kSortPathAscending);
    g_api.setReqFlags(kReqFileName | kReqPath | kReqFullPath);
    g_api.setMatchPath(FALSE);
    g_api.setSearch(L"");
    const BOOL ok = g_api.query(TRUE);
    if (!ok && g_api.getError() != 0) return false;   // 客户端不在 → 报 7
    return true;
}

int EverythingQuery(const Query& q, bool pathMode, std::vector<Hit>& out) {
    out.clear();
    std::lock_guard<std::mutex> lk(g_apiMu);
    if (!LoadApiLocked()) return -1;

    g_api.reset();
    g_api.setMax(kMaxResults);
    g_api.setSort(kSortPathAscending);
    g_api.setReqFlags(kReqFileName | kReqPath | kReqFullPath);
    g_api.setMatchPath(pathMode ? TRUE : FALSE);
    const std::wstring search = BuildSearch(q, pathMode);
    g_api.setSearch(search.c_str());
    if (!g_api.query(TRUE)) return -1;

    const DWORD n = g_api.numResults();
    for (DWORD i = 0; i < n; ++i) {
        wchar_t buf[2048]{};
        const DWORD len = g_api.fullPath(i, buf, (DWORD)std::size(buf));
        if (!len || len >= std::size(buf)) continue;
        Hit hit;
        hit.path.assign(buf, len);
        hit.isFolder = g_api.isFolder(i) != FALSE;
        // 客户端侧再兜一道：Everything 的 ! 过滤已在索引侧做，这里防关键词子串漏网。
        if (q.isFile == hit.isFolder) continue;
        out.push_back(std::move(hit));
    }
    return (int)out.size();
}

// ---- 按需拉起客户端 / GUI 兜底 ----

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

std::wstring EverythingSearchText(const Query& q, bool pathMode) {
    return BuildSearch(q, pathMode);
}

bool EverythingInstalled() {
    return !EverythingExePath().empty();
}

EnsureResult EnsureEverythingClient() {
    if (EverythingAvailable()) return EnsureResult::Ready;
    const std::wstring exe = EverythingExePath();
    if (exe.empty()) return EnsureResult::NotInstalled;

    // -startup = 后台模式：不弹搜索窗口，但会在当前用户会话注册 SDK 所需的 IPC 窗口。
    HINSTANCE h = ShellExecuteW(nullptr, L"open", exe.c_str(), L"-startup", nullptr, SW_HIDE);
    if ((INT_PTR)h <= 32) return EnsureResult::GuiFallback;
    for (int i = 0; i < 30; ++i) {          // 最多 3 秒，工作线程里等，不卡 UI
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (EverythingAvailable()) return EnsureResult::Launched;
    }
    return EnsureResult::GuiFallback;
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
