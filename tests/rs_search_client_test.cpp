// rs_search_client_test.cpp — rs-search 管道协议与客户端过滤的离线断言。
// 用测试自建的命名管道模拟 rs --serve，不需要管理员、不需要真实索引。
#include "rs_search_client.h"

#include <windows.h>

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

static int g_fail = 0;
static void Check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok   " : "FAIL ", what);
    if (!ok) ++g_fail;
}

namespace {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

std::string Utf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

struct FakeServer {
    std::wstring pipeName;
    std::string reply;
    std::string request;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    std::thread thread;
    HANDLE ready = nullptr;

    ~FakeServer() { Stop(); }

    bool Start(const std::wstring& name, std::string body) {
        pipeName = name;
        reply = std::move(body);
        ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        pipe = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX,
                                PIPE_TYPE_BYTE | PIPE_WAIT, 1, 1 << 16, 1 << 16, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) return false;
        thread = std::thread([this] {
            SetEvent(ready);
            const BOOL connected = ConnectNamedPipe(pipe, nullptr);
            if (!connected && GetLastError() != ERROR_PIPE_CONNECTED) return;
            char buf[4096];
            DWORD n = 0;
            if (ReadFile(pipe, buf, (DWORD)sizeof(buf), &n, nullptr) && n > 0)
                request.assign(buf, n);
            DWORD written = 0;
            WriteFile(pipe, reply.data(), (DWORD)reply.size(), &written, nullptr);
            FlushFileBuffers(pipe);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        });
        WaitForSingleObject(ready, 5000);
        return true;
    }

    void Stop() {
        if (thread.joinable()) thread.join();
        if (ready) { CloseHandle(ready); ready = nullptr; }
        if (pipe != INVALID_HANDLE_VALUE) { CloseHandle(pipe); pipe = INVALID_HANDLE_VALUE; }
    }
};

std::wstring NewPipeName(int index) {
    // 每个用例一个新实例名，避免同一进程里 pipe 名字复用造成的状态残留。
    return L"\\\\.\\pipe\\FlowtaryRsSearchTest-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(index);
}

} // namespace

int main() {
    df::RsSearchSetTestPipeName(NewPipeName(0));
    Check(!df::RsSearchAvailable(), "no pipe -> unavailable");

    wchar_t temp[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, temp)) { std::printf("FAIL: GetTempPathW\n"); return 1; }
    const std::wstring root = std::wstring(temp) + L"flowtary-rs-test-" + std::to_wstring(GetCurrentProcessId());
    const std::wstring dirA = root + L"\\电烙铁测试";
    const std::wstring dirB = root + L"\\probe-folder";
    const std::wstring fileA = dirA + L"\\inside.txt";
    const std::wstring fileB = dirB + L"\\probe-doc.txt";
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW(dirA.c_str(), nullptr);
    CreateDirectoryW(dirB.c_str(), nullptr);
    for (const auto& f : {fileA, fileB}) {
        HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }

    const std::string body =
        Utf8(dirA) + "\n" + Utf8(dirB) + "\n" + Utf8(fileA) + "\n" + Utf8(fileB) +
        "\n... 999 more\n";

    FakeServer server;
    if (!server.Start(NewPipeName(1), body)) { std::printf("FAIL: Start server\n"); return 1; }
    df::RsSearchSetTestPipeName(NewPipeName(1));
    Check(df::RsSearchAvailable(), "live pipe -> available");

    df::Query q;
    q.words = {L"probe"};
    q.isFile = true;
    std::vector<df::Hit> hits;
    int n = df::RsSearchQuery(q, false, hits);
    Check(server.request == "probe", "request carries the query text as UTF-8");
    Check(n == 2, "file query keeps the two files");
    Check(hits.size() == 2 && !hits[0].isFolder && !hits[1].isFolder, "file query drops folders");
    Check(hits.size() == 2 && hits[0].path == fileA && hits[1].path == fileB,
          "file paths decode from UTF-8, ... more line ignored");
    server.Stop();

    FakeServer folders;
    if (!folders.Start(NewPipeName(2), body)) { std::printf("FAIL: Start folder server\n"); return 1; }
    df::RsSearchSetTestPipeName(NewPipeName(2));
    q.isFile = false;
    hits.clear();
    n = df::RsSearchQuery(q, false, hits);
    Check(n == 2, "folder query keeps the two folders");
    Check(hits.size() == 2 && hits[0].isFolder && hits[1].isFolder, "folder query drops files");
    Check(hits.size() == 2 && hits[0].path == dirA && hits[1].path == dirB,
          "Chinese folder path round-trips through UTF-8");
    folders.Stop();

    FakeServer excludes;
    if (!excludes.Start(NewPipeName(3), body)) { std::printf("FAIL: Start exclude server\n"); return 1; }
    df::RsSearchSetTestPipeName(NewPipeName(3));
    q.isFile = true;
    q.excludes = {L"inside"};
    hits.clear();
    n = df::RsSearchQuery(q, false, hits);
    Check(n == 1 && hits.size() == 1 && hits[0].path == fileB, "exclude terms filter client-side");
    excludes.Stop();

    df::RsSearchSetTestPipeName(NewPipeName(4));
    hits.clear();
    Check(df::RsSearchQuery(q, true, hits) == -1, "path mode is unsupported and asks for a fallback");

    DeleteFileW(fileA.c_str());
    DeleteFileW(fileB.c_str());
    RemoveDirectoryW(dirA.c_str());
    RemoveDirectoryW(dirB.c_str());
    RemoveDirectoryW(root.c_str());

    if (g_fail) { std::printf("\n%d FAILED\n", g_fail); return 1; }
    std::printf("\nall passed\n");
    return 0;
}
