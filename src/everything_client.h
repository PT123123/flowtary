#pragma once
// everything_client.h — Everything 的「按需打开搜索窗口」入口（不再链接 SDK）。
//
// 2026-12-09：Flowtary 剥掉了 Everything64.dll 依赖。自建索引（rs 管道 /
// GoZ 快照）是唯一自动后端；Everything 只在用户明确按「用 Everything 搜索」
// 时以 `Everything.exe -s <词>` 打开它自己的窗口，Flowtary 不加载 SDK、
// 不依赖用户会话里常驻的 Everything 客户端，也不把结果读回列表。
#include "df_search.h"

#include <string>

namespace df {
// 本机是否装了 Everything.exe（用于决定要不要给「用 Everything 搜索」动作行）。
bool EverythingInstalled();

// 把 d/f 的结构化查询转成 Everything 原生搜索文本（folder:/file:/! 规则）。
std::wstring EverythingSearchText(const Query& q, bool pathMode);

// 打开 Everything 搜索窗口并把文本填进搜索框（-s）。窗口可见即确认。
bool LaunchEverythingSearch(const std::wstring& text);
} // namespace df
