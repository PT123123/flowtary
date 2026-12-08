#pragma once
// rs_search_client.h — WinRust rust-search（rs --serve）命名管道客户端。
//
// 自建索引可用时优先于 Everything：管道服务由 SYSTEM 计划任务常驻，
// 索引是 NTFS MFT/USN 全盘索引；本模块只查询，不建索引、不枚举目录、
// 不启动外部进程。
//
// 协议（见 plugins/rust-search/src/main.rs serve()）：
//   管道名  \\.\pipe\rs-search-<盘符>
//   请求    一行 UTF-8 关键词，空格分隔，全部为 AND 文件名子串匹配
//   回复    换行分隔的完整路径（UTF-8）；末尾可能有 "... N more" 行
// 服务端每个连接只处理一次查询，回复后断开。协议没有文件夹/排除词参数，
// 两类过滤在客户端完成（isFolder 用 GetFileAttributesW 判定）。
#include "df_search.h"

#include <string>
#include <vector>

namespace df {
// 任一固定盘的 rs-search 管道存在即视为可用。只做 WaitNamedPipe 探测，
// 不连接、不启动进程；成功结果缓存 3 秒，避免每次按键都碰管道。
bool RsSearchAvailable();

// 查询所有可用盘的 rs-search 服务并合并结果。q.isFile 与 q.excludes 在
// 客户端过滤。返回命中数；-1 = 后端不可用或不支持该查询（pathMode，
// rs 只在文件名上匹配，路径片段交给其它后端）。
int RsSearchQuery(const Query& q, bool pathMode, std::vector<Hit>& out);

#if defined(FLOWTARY_TEST_RS_PIPE)
// 单测钩子：把客户端指向测试自建的管道，跳过固定盘枚举。
void RsSearchSetTestPipeName(const std::wstring& name);
#endif
} // namespace df
