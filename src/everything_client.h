#pragma once
// everything_client.h — Everything 1.4 SDK 查询封装（动态加载 Everything64.dll）。
//
// 只在 Flowtary 自建索引不可用时作为兜底后端：走 Everything 已建好的 NTFS/USN 索引，
// 不建索引、不枚举目录、不启动外部进程（客户端窗口必须已在用户会话里存在）。
// SDK 是全局状态（SetSearch/Query 无每查询参数），所有导出调用都在本模块内部互斥。
#include "df_search.h"

namespace df {
// 本机是否装了 Everything.exe（用于决定要不要给「无结果 → 用 Everything 搜索」入口）。
bool EverythingInstalled();

// 探测 SDK 是否可用：DLL 能加载 + 导出齐全 + Everything 客户端 IPC 窗口在当前会话可见。
// 只有 SYSTEM 服务在 Session 0 跑、没有用户会话客户端时返回 false（SDK 会报 INVALIDCALL）。
bool EverythingAvailable();

// 查询 Everything 索引。q.isFile=false → folder: 限定；excludes → ! 前缀；
// pathMode=true 时把整词按路径文本交给 Everything（它默认就匹配全路径）。
// 返回命中数；-1 = SDK/IPC 不可用（调用方据此回退其它后端）。
int EverythingQuery(const Query& q, bool pathMode, std::vector<Hit>& out);

// 把 d/f 的结构化查询转成 Everything 原生搜索文本（folder:/! 规则同上）。
std::wstring EverythingSearchText(const Query& q, bool pathMode);

// 保证用户会话里有 Everything IPC 客户端。探活失败时拉起 `Everything.exe -startup`
// （后台、不弹窗），最多等 3 秒；仍连不上则交给调用方走 GUI 搜索兜底。
enum class EnsureResult { Ready, Launched, GuiFallback, NotInstalled };
EnsureResult EnsureEverythingClient();

// 最后兜底：打开 Everything 搜索窗口并把文本填进搜索框（-s）。
bool LaunchEverythingSearch(const std::wstring& text);
} // namespace df
