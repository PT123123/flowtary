// Everything 动作行的纯文本断言（2026-12-09：SDK/DLL 依赖已剥离）。
// 这里不再探测 IPC、不再查询 Everything；只验证 `-s` 窗口搜索文本的构造，
// 以及本机是否安装（打印，不断言，避免绑死某台机器）。
#include "everything_client.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
static void Check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok   " : "FAIL ", what);
    if (!ok) ++g_fail;
}

int main() {
    df::Query textQ;
    textQ.isFile = false;
    textQ.words = {L"电烙铁"};
    textQ.excludes = {L"temp"};
    const std::wstring folder = df::EverythingSearchText(textQ, false);
    Check(folder.find(L"folder:") == 0, "folder mode starts with folder:");
    Check(folder.find(L"!temp") != std::wstring::npos, "excludes become Everything ! terms");

    textQ.isFile = true;
    const std::wstring file = df::EverythingSearchText(textQ, true);
    Check(file.find(L"file:") == 0, "file mode starts with file:");
    Check(file.find(L"电烙铁") != std::wstring::npos, "UTF-16 query text survives");
    Check(file.find(L"folder:") == std::wstring::npos, "file mode does not add folder:");

    std::printf("installed=%d\n", (int)df::EverythingInstalled());

    if (g_fail) { std::printf("\n%d FAILED\n", g_fail); return 1; }
    std::printf("\nall passed\n");
    return 0;
}
