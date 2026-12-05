#pragma once
// everything_client.h — Everything 1.4 SDK 查询封装（动态加载 Everything64.dll）。
//
// 只在 Flowtary 自建索引不可用时作为兜底后端：走 Everything 已建好的 NTFS/USN 索引，
// 不建索引、不枚举目录、不启动外部进程（客户端窗口必须已在用户会话里存在）。
// SDK 是全局状态（SetSearch/Query 无每查询参数），所有导出调用都在本模块内部互斥。
#include "df_search.h"

namespace df {
// 探测 SDK 是否可用：DLL 能加载 + 导出齐全 + Everything 客户端 IPC 窗口在当前会话可见。
// 只有 SYSTEM 服务在 Session 0 跑、没有用户会话客户端时返回 false（SDK 会报 INVALIDCALL）。
bool EverythingAvailable();

// 查询 Everything 索引。q.isFile=false → folder: 限定；excludes → ! 前缀；
// pathMode=true 时把整词按路径文本交给 Everything（它默认就匹配全路径）。
// 返回命中数；-1 = SDK/IPC 不可用（调用方据此回退其它后端）。
int EverythingQuery(const Query& q, bool pathMode, std::vector<Hit>& out);
} // namespace df
