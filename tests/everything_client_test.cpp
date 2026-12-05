// Everything SDK 兜底通道的最小断言（需要用户会话里有 Everything 客户端窗口）。
// 不随 ctest 默认跑；手动构建/运行用于验证环境是否已具备 SDK + IPC 条件。
#include "everything_client.h"

#include <cstdio>
#include <algorithm>
#include <string>

static int g_fail = 0;
static void Check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok   " : "FAIL ", what);
    if (!ok) ++g_fail;
}

int main(int argc, char** argv) {
    // 纯文本层：不需要 IPC，也不依赖本机安装
    df::Query textQ;
    textQ.isFile = false;
    textQ.words = {L"电烙铁"};
    textQ.excludes = {L"temp"};
    const std::wstring text = df::EverythingSearchText(textQ, false);
    Check(text.find(L"folder:") != std::wstring::npos, "folder-mode search text limits to folders");
    Check(text.find(L"!temp") != std::wstring::npos, "excludes become Everything ! terms");

    // Everything 是否安装是本机的真实状态，只打印不断言，避免测试绑死某台机器。
    std::printf("installed=%d\n", (int)df::EverythingInstalled());

    (void)argc; (void)argv;
    if (!df::EverythingAvailable()) {
        std::printf("SKIP: Everything SDK/IPC unavailable (DLL missing or no client window in session)\n");
        return 0;
    }

    df::Query q;
    q.isFile = false;                 // d: 文件夹
    q.words = {L"电烙铁"};
    std::vector<df::Hit> hits;
    const int n = df::EverythingQuery(q, false, hits);
    Check(n >= 0, "Everything query succeeded");
    // 环境无关：只断言返回的都是文件夹，且至少有一条路径以「电烙铁」结尾。
    const bool found = std::any_of(hits.begin(), hits.end(), [](const df::Hit& h) {
        if (!h.isFolder) return false;
        const std::wstring& p = h.path;
        return p.size() >= 3 && p.compare(p.size() - 3, 3, L"\u7535\u70d9\u94c1") == 0;
    });
    Check(found, "d 电烙铁 returns a matching folder via Everything");

    // file: 过滤：同一个词不应再返回文件夹
    q.isFile = true;
    hits.clear();
    const int nf = df::EverythingQuery(q, false, hits);
    Check(nf >= 0, "file-mode query succeeded");
    const bool anyFolder = std::any_of(hits.begin(), hits.end(), [](const df::Hit& h) { return h.isFolder; });
    Check(!anyFolder, "file mode excludes folders");

    if (g_fail) { std::printf("\n%d FAILED\n", g_fail); return 1; }
    std::printf("\nall passed\n");
    return 0;
}
