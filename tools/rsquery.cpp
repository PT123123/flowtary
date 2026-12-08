// rsquery — d/f 的 rs-search 管道手工冒烟工具（只查询，不建索引、不启动服务）。
//   rsquery f <词...>   文件
//   rsquery d <词...>   文件夹
// 输出命中路径、命中数与耗时；后端不可用时 exit 2。
// 用 wmain 接收 UTF-16 参数：中文查询不经过控制台 ANSI 代码页，避免冒烟工具
// 自己把词弄坏（Flowtary 内部的 Query.words 本来就是 UTF-16）。
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "rs_search_client.h"

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::printf("usage: rsquery f|d <term>...\n");
        return 1;
    }
    df::Query q;
    q.isFile = argv[1][0] != L'd';
    for (int i = 2; i < argc; ++i) {
        if (argv[i][0]) q.words.emplace_back(argv[i]);
    }
    std::printf("available=%d\n", (int)df::RsSearchAvailable());
    const ULONGLONG t0 = GetTickCount64();
    std::vector<df::Hit> hits;
    const int n = df::RsSearchQuery(q, false, hits);
    const ULONGLONG elapsed = GetTickCount64() - t0;
    std::printf("result=%d hits=%zu elapsed=%llums\n", n, hits.size(),
                (unsigned long long)elapsed);
    for (const auto& h : hits) {
        char utf8[32768]{};
        WideCharToMultiByte(CP_UTF8, 0, h.path.c_str(), (int)h.path.size(),
                            utf8, (int)sizeof(utf8) - 1, nullptr, nullptr);
        std::printf("%s  %s\n", h.isFolder ? "DIR " : "FILE", utf8);
    }
    return n < 0 ? 2 : 0;
}
