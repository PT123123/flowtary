# 搜索内存与性能账本（2026-12-09）

先回答最容易误解的一点：**Flowtary 的几十 MB 不是索引的体量；全盘索引在 SYSTEM 的 `rs.exe` 里。** `flowtary.exe` 只是 UI/调度器，通过命名管道把一行关键词发给 `rs.exe`，再把换行分隔的路径读回来。所以“Flowtary 才几十 MB，能索引到啥”这个前提不成立——索引不在它身上。

## 1. 进程分工与实测内存

| 进程 | 会话 | 工作集 | 私有内存 | 职责 |
| :--- | :--- | ---: | ---: | :--- |
| `flowtary.exe` | 1 | 38.5 MB | 6.4 MB | 热键、UI 调度、d/f 解析、结果渲染 |
| `flowtary-slint.exe` | 1 | 48.9 MB | 18.8 MB | Slint 渲染器 |
| `rs.exe` | 0 (SYSTEM) | **211.2 MB** | **205.8 MB** | **全盘名称索引 + 管道查询** |
| Everything SYSTEM 服务 | 0 | 5.6 MB | 4.0 MB | 仅索引服务（客户端已退出） |
| Everything 用户客户端 | 1 | 已退出 | 已退出 | 剥离前 290.6 / 317.6 MB |

`rs.exe` 还持有 217 MB 的磁盘快照：`C:\Windows\System32\config\systemprofile\AppData\Local\rs-search\index-C.bin`（SYSTEM 配置目录，普通权限看不了）。

## 2. 它到底索引了什么

- C: 上**所有固定 NTFS 卷的文件名与目录名**：本次实测 **5,605,153 条**。每条是「MFT record 号 → 父 record 号 + 名称」，查询时按 FRN 链拼出完整路径。
- 不索引文件内容、大小、时间、扩展名（扩展名只是名称的一部分）；不做非 NTFS / 网络盘 / 非固定盘。
- 一个 FRN 只保留一个名字，硬链接别名丢弃——这是已豁免的取舍，不是遗漏。
- 首建（我们的 `serve-rs --scan-only`）：5,605,153 条 / **21.7 秒** / 27 个检查点 / 217 MB 快照；之后靠 USN journal 增量，查询直接读内存索引。

## 3. 查询性能对照

| 查询 | rs 管道（实测） | Everything（文档记录） |
| :--- | ---: | ---: |
| 英文窄查询 | 31–63 ms | 15–30 ms |
| 中文窄查询 | 78–94 ms | ~30 ms |
| 文件夹查询 | 47–94 ms（含客户端过滤） | 服务端 `folder:`，通常同量级 |
| 结果上限 | 100 条/盘 | 可配置，通常更大 |

- 差距是真实的，约 2–3 倍，但都低于 100 ms 的人类感知阈值；日常 `d/f` 的体验差距没有数字看起来那么大。
- rs 的查询是**对约 560 万个名称做并行子串扫描**（最多 8 线程）+ 排名，没有 Everything 那种长期打磨的索引/查询结构；中文分支还会对每个非 ASCII 名称做一次 `to_lowercase()` 分配，所以中文慢一截。
- Everything 的 82 MB 是磁盘数据库；它在用户会话客户端里的内存表示也有 300 MB 级。`rs` 的 217 MB 快照 + 206 MB 私有内存是同一类成本，只是格式/压缩不同。
- 真正会拉开差距的是**复杂查询**：路径匹配、`ext:`/`dm:`、正则/布尔、大结果集、内容搜索——这些 rs 目前没有，属于功能缺口而不是单纯速度差。

## 4. 剥离 Everything 前后的总账

| 状态 | 工作集合计（含 Flowtary UI） | 私有内存合计 |
| :--- | ---: | ---: |
| 剥离前（Everything 客户端常驻） | ~590 MB | ~612 MB |
| 剥离后（只剩 rs + UI + Everything 服务） | ~304 MB | ~318 MB |

- 释放约 **290 MB 工作集 / 318 MB 私有内存**；索引本身仍在，约 **206 MB 私有内存**，从用户会话转到了 Session 0 的 SYSTEM 服务。
- 如果按「用 Everything 搜索」动作行打开它的窗口，它会重新加载约 300 MB；这是按需成本，关掉窗口后由用户决定是否保留。
- `rs.exe` 的 206 MB 不是泄漏：90 秒 idle + 20 轮增删的采样里句柄 112 不变、非分页池下降、CPU 均值 4%。

## 5. 为什么不让 Flowtary 自己持有索引

- 那样 `flowtary.exe` 会变成 250 MB 级进程，UI 崩溃/重启就丢索引；现在索引在独立 SYSTEM 服务里，UI 只是薄客户端，退出/升级不影响索引。
- 管道协议只有「一行词 → 换行路径」，没有 SDK 全局状态，也没有把第三方 DLL 塞进 UI 进程。

## 6. 现在还剩什么差距

- 路径片段查询（`f C:\foo\bar`）：rs 只匹配文件名，Flowtary 会回退；没有 GoZ 快照时最终只能靠 Everything 动作行。
- `ext:` / `dm:` / 通配符 / 正则 / 布尔 / 大小时间过滤：没有。
- `d` 文件夹查询在客户端过滤服务端前 100 条，极端情况下可能漏文件夹。
- 非 NTFS / 网络盘 / 内容搜索：没有。
- 长时运行、journal 断档、批量变更：阶段 E 只做了 90 秒 idle+增量和重启恢复。

这些是「保留 Everything 动作行」的理由；不是 rs 索引规模不够——560 万条已经覆盖 C 盘全部名称。

## 7. 在哪里看这些数字

```powershell
# 索引服务
Get-Process rs | Select-Object Id,SessionId,
  @{n='WS_MB';e={[math]::Round($_.WorkingSet64/1MB,1)}},
  @{n='Private_MB';e={[math]::Round($_.PrivateMemorySize64/1MB,1)}}

# UI
Get-Process flowtary-*,flowtary-slint | Select-Object ProcessName,
  @{n='WS_MB';e={[math]::Round($_.WorkingSet64/1MB,1)}},
  @{n='Private_MB';e={[math]::Round($_.PrivateMemorySize64/1MB,1)}}
```

任务管理器 → 详细信息 → 选择列「工作集(内存)」「提交大小」，找 `rs.exe`（SYSTEM，会话 0）；资源监视器 → 内存也可以。

## 8. 边界

以上是 2026-12-09 单机实测（C: 5,605,153 条，后台负载未隔离），不是跨机器基准；不同卷的文件数、名称长度、杀软过滤驱动都会改变数字。长时/断档曲线仍未做，见 `SEARCH_REFACTOR_TODO.md` 阶段 E。
