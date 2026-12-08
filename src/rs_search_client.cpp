// rs_search_client.cpp — WinRust rust-search 命名管道客户端（只读查询）。
//
// 管道 ACL 由 rs --serve/--install 设置：SYSTEM、Administrators 和安装用户
// 可读写。客户端不建索引、不改卷状态、不启动 rs.exe；服务不在时只是一次
// 干净的「不可用」，路由退回 Everything/Windows Search。
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "rs_search_client.h"

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace df {
namespace {

constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\rs-search-";
constexpr size_t kMaxReplyBytes = 8u << 20;   // 100 条路径远小于此；防御异常服务端

#ifdef FLOWTARY_TEST_RS_PIPE
std::wstring g_testPipe;
#endif

std::wstring PipeName(wchar_t drive) {
    std::wstring name = kPipePrefix;
    name.push_back(drive);
    return name;
}

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)std::towlower((wint_t)c);
    return s;
}

std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

std::string ToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

bool IsWorkshopPath(const std::wstring& path) {
    static const std::wstring prefix = L"C:\\workshop\\";
    return path.size() >= prefix.size() &&
        CompareStringOrdinal(path.c_str(), (int)prefix.size(), prefix.c_str(),
                             (int)prefix.size(), TRUE) == CSTR_EQUAL;
}

bool FixedDrives(std::vector<wchar_t>& out) {
    const DWORD mask = GetLogicalDrives();
    if (!mask) return false;
    for (wchar_t d = L'A'; d <= L'Z'; ++d) {
        if (!(mask & (1u << (d - L'A')))) continue;
        const std::wstring root = std::wstring(1, d) + L":\\";
        if (GetDriveTypeW(root.c_str()) == DRIVE_FIXED) out.push_back(d);
    }
    return !out.empty();
}

// 把服务端回复转换成 df::Hit。rs 不认识 folder:/排除词，两类过滤都在这里做。
// isFolder 只能靠一次属性查询得到；100 条路径串行 stat 在冷缓存下要几十毫秒，
// 因此先并行取属性，再按服务端顺序组装结果。
int ApplyReply(const std::string& reply, const Query& q, std::vector<Hit>& out) {
    std::vector<std::wstring> paths;
    size_t pos = 0;
    while (pos < reply.size()) {
        const size_t nl = reply.find('\n', pos);
        std::string line = reply.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? reply.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        // 末尾的 "... N more" 不是路径
        if (line.size() > 5 && line.compare(0, 4, "... ") == 0 &&
            line.compare(line.size() - 5, 5, " more") == 0) continue;

        std::wstring path = FromUtf8(line);
        if (path.empty()) continue;

        const std::wstring lower = Lower(path);
        bool excluded = false;
        for (const auto& e : q.excludes) {
            if (e.empty()) continue;
            if (lower.find(Lower(e)) != std::wstring::npos) { excluded = true; break; }
        }
        if (excluded) continue;
        paths.push_back(std::move(path));
    }
    if (paths.empty()) return 0;

    std::vector<char> isFolder(paths.size(), 0);
    std::atomic<size_t> next{0};
    auto statWorker = [&] {
        for (;;) {
            const size_t i = next.fetch_add(1, std::memory_order_relaxed);
            if (i >= paths.size()) break;
            const DWORD attrs = GetFileAttributesW(paths[i].c_str());
            isFolder[i] = (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
        }
    };
    unsigned threads = std::max(1u, std::min(4u, std::thread::hardware_concurrency()));
    if (threads > 1 && paths.size() >= 24) {
        std::vector<std::thread> pool;
        for (unsigned t = 1; t < threads; ++t) pool.emplace_back(statWorker);
        statWorker();
        for (auto& th : pool) th.join();
    } else {
        statWorker();
    }

    int added = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
        const bool folder = isFolder[i] != 0;
        // f 查询不要文件夹，d 查询不要文件；与 EverythingQuery 的客户端过滤同口径。
        if (q.isFile == folder) continue;

        bool duplicate = false;
        for (const auto& h : out) {
            if (CompareStringOrdinal(h.path.c_str(), (int)h.path.size(),
                                     paths[i].c_str(), (int)paths[i].size(), TRUE) == CSTR_EQUAL) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;

        Hit hit;
        hit.path = std::move(paths[i]);
        hit.isFolder = folder;
        hit.workshop = IsWorkshopPath(hit.path);
        out.push_back(std::move(hit));
        ++added;
    }
    return added;
}

// 连接一个盘的服务，发查询并读完回复。true = 服务应答过（即使 0 命中）。
bool QueryPipe(const std::wstring& name, const std::string& request,
               std::vector<Hit>& out, const Query& q) {
    if (!WaitNamedPipeW(name.c_str(), 0)) return false;
    HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    const bool wrote = WriteFile(pipe, request.data(), (DWORD)request.size(), &written, nullptr) != FALSE &&
        written == request.size();
    if (!wrote) { CloseHandle(pipe); return false; }

    std::string reply;
    char buf[8192];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(pipe, buf, (DWORD)sizeof(buf), &n, nullptr)) {
            const DWORD err = GetLastError();
            // 服务端写完回复就断开；断管是正常结束
            if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED) break;
            CloseHandle(pipe);
            return false;
        }
        if (n == 0) break;
        if (reply.size() + n > kMaxReplyBytes) { CloseHandle(pipe); return false; }
        reply.append(buf, n);
    }
    CloseHandle(pipe);
    ApplyReply(reply, q, out);
    return true;
}

bool ProbeAnyPipe() {
#ifdef FLOWTARY_TEST_RS_PIPE
    if (!g_testPipe.empty()) return WaitNamedPipeW(g_testPipe.c_str(), 0) != 0;
#endif
    std::vector<wchar_t> drives;
    if (!FixedDrives(drives)) return false;
    for (wchar_t d : drives) {
        if (WaitNamedPipeW(PipeName(d).c_str(), 0)) return true;
    }
    return false;
}

} // namespace

bool RsSearchAvailable() {
    static std::mutex mu;
    static ULONGLONG lastCheck = 0;
    static bool lastOk = false;
    std::lock_guard<std::mutex> lk(mu);
    const ULONGLONG now = GetTickCount64();
    // 成功结果缓存 3 秒：管道存在期间每次按键都探测是多余开销；
    // 失败不缓存，服务刚启动时下一轮立刻能发现。
    if (lastOk && now - lastCheck < 3000) return true;
    lastOk = ProbeAnyPipe();
    lastCheck = now;
    return lastOk;
}

int RsSearchQuery(const Query& q, bool pathMode, std::vector<Hit>& out) {
    out.clear();
    if (pathMode) return -1;   // rs 只在文件名上做子串匹配，路径片段交给其它后端

    std::wstring text;
    for (size_t i = 0; i < q.words.size(); ++i) {
        if (q.words[i].empty()) continue;
        if (!text.empty()) text.push_back(L' ');
        text += q.words[i];
    }
    if (text.empty()) return -1;
    const std::string request = ToUtf8(text);
    if (request.empty()) return -1;

    bool answered = false;
#ifdef FLOWTARY_TEST_RS_PIPE
    if (!g_testPipe.empty()) {
        answered = QueryPipe(g_testPipe, request, out, q);
    } else
#endif
    {
        std::vector<wchar_t> drives;
        if (FixedDrives(drives)) {
            for (wchar_t d : drives) {
                if (QueryPipe(PipeName(d), request, out, q)) answered = true;
            }
        }
    }
    if (!answered) { out.clear(); return -1; }
    return (int)out.size();
}

#if defined(FLOWTARY_TEST_RS_PIPE)
void RsSearchSetTestPipeName(const std::wstring& name) {
    g_testPipe = name;
}
#endif
} // namespace df
