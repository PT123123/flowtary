# 搜索改造剩余工作（WinRust 路线，2026-12-08）

目标：Flowtary 达到 Everything 级别的全盘搜索体验。结论：**技术路径已通，剩下的是一次实机证据 + 一个风险决定 + 工程量**。本文只记「还差什么」；选型的来龙去脉见 `SEARCH_ENGINE_SELECTION.md`、`EVERYTHING_FALLBACK.md`，整机约束见 `SEARCH_RESOURCE_ARCHITECTURE.md`、`INDEXER_HOST_VALIDATION.md`。

## 0. 前提变更（2026-12-08 用户明确）

这几条推翻了旧文档里的保守设定，后续不要再拿它们当 blockers：

| 旧设定 | 现状 |
| :--- | :--- |
| 「不能静默丢硬链接别名」是硬需求 | **不是用户提的需求**，是 `INDEXER_HOST_VALIDATION.md` 项目自己加的完整性目标，已豁免。USN 每 FRN 只存一个主名可以接受 |
| 不接受管理员 / SYSTEM 服务 / 改系统搜索 | **用户明确接受**。WinRust 的 `rs --install` 注册每盘一个 SYSTEM 计划任务（RunLevel Highest）、manifest `requireAdministrator`，可以照做 |
| 生产 C 卷必须先做一次完整物理卷采集 | **不要做一次性整卷**。之前把机器跑满是旧 `fd` 逐目录遍历（三路重叠 + ReadDirectoryChangesW），不是 `FSCTL_ENUM_USN_DATA` 卷级批量元数据。改为分批续跑 |
| 拼音搜索 | `SEARCH_POLICY.md` 已定调「拼音是输入法的职责」并下线。WinRust 只有大小写不敏感子串匹配，**不算倒退** |

WinRust 的 LICENCE 是 MIT（Copyright 2026 Lemxy），Flowtary 无 LICENSE 文件；整合时在源文件头保留原版权声明即可。其 USN 名字解码为 UTF-16 → `String::from_utf16_lossy`，本机中文路径实测完整。

## 1. 剩余阶段总览

| 阶段 | 状态 | 产出 | 通过标准 |
| :--- | :--- | :--- | :--- |
| A. 分批 USN 探针 | **已通过（2026-12-08 实跑）** | `logs/indexer/usn-cursor-20261208-232243/summary.json` + `batches.jsonl` | 资源随记录数趋平、停止后回落；无持续增长 |
| B. 资源风险决定 | **已结：不放宽门槛** | 重启后基线达标，见 §3 | 见 §3 |
| C. `rs.exe` 外部服务验证 | **已完成（2026-12-08 实机）** | 编译出的 `rs.exe`，Flowtary 侧一个薄管道客户端 | 真实查询走通、Everything 兜底保留 |
| D. 源码移植（可选，验证通过后） | **已完成（2026-12-09 验证；未切生产）** | `indexer/` 内 WinRust 核心 + 本地增强 | 分批/停止条件、整机资源守卫、断档受控重建 |
| E. 生产验收 | **部分（2026-12-09）** | 初建 / 增量 / 暂停恢复 / 重启 / 断档的整机六项曲线 | 与 `SEARCH_RESOURCE_ARCHITECTURE.md` 的验收口径一致 |

## 2. 阶段 A：分批 USN 游标探针（最先做）

**已交付**：`tools/run_usn_cursor_probe.bat`（双击、一次 UAC）、`tools/usn_cursor_probe.ps1`。不重写 Rust，复用现成的 `indexer/target/release/flowtary-indexer.exe probe-volume --mechanism enum-usn`。

运行方式：每批只读 4 页（本机实测约 9,700 条），子进程**真的退出**（卷句柄和内核池分配全部释放），空档 8 秒再开下一批；默认 24 批约 23 万条。Idle 优先级、单批 120 秒超时强杀、indexer 自带资源守卫触发即停、游标 `next_frn_cursor` 落盘可续跑。整机采样沿用 indexer 的六项计数器（3 秒 preflight + 10 秒 cooldown）。

已验证：PowerShell 7 语法解析通过；低权限试跑确认 `#requires -RunAsAdministrator` 生效（未触发卷访问）。

**2026-12-08 实跑结果**（管理员会话，`logs/indexer/usn-cursor-20261208-232243/`）：

- 24 批、229,512 条记录，游标推进到 232,960，未到卷尾；`stop_reason=batch-limit`，资源守卫未触发。
- `system_handles_delta=-40`，`nonpaged_pool_delta_mb=+4.34`，`review_resource_trend=false`。
- 逐批曲线：System 句柄在 10,700–10,940 之间横盘；非分页池 853–884 MiB 区间震荡，无正斜率；分页池从 1.196 GiB 缓慢涨到 1.232 GiB（+36 MiB / 10 分钟），属于后台活动与文件缓存，未见随记录数的持续增长。
- 结论：本机 C 卷的 `FSCTL_ENUM_USN_DATA` 卷级批量元数据通道可以长期分批跑；此前「跑满机器」是旧 `fd` 三路重叠 + 目录遍历，不是这条通道。

判断口径：
- `summary.json` 的 `system_handles_delta` / `nonpaged_pool_delta_mb`：跨批的 first vs last 样本差，背景活动也计入，**不是泄漏证明**，只看趋势。
- `batches.jsonl` 逐批画「已处理记录数 vs System 句柄 / 内核池」：正斜率且停止后不回落 → 立刻停，此路不安全；趋平 → 这条卷级通道在本机可长期跑。
- `review_resource_trend=true`（句柄差 >500 或池差 >64 MiB）只表示需要人工复核，不是自动判定失败。

这一步过了才动索引器代码；它是「直接接 `rs.exe`」还是「搬源码重写」的前置证据。

## 3. 阶段 B：资源风险决定（已结，2026-12-08）

最新基线（`INDEXER_HOST_VALIDATION.md`）：System 句柄 28,267（门槛 10 万，过）、分页池 3.06 GiB（门槛 4 GiB，过）、**非分页池 2.22 GiB（门槛 2 GiB，越线 0.22 GiB）**。

**2026-12-08 结论：不选①也不选②，不需要放宽。** 本机在 22:22 重启后复测：System 句柄 10,879、非分页池 0.86 GiB、分页池 1.19 GiB，六项门槛全部通过；阶段 A 的 24 批实跑也没有把非分页池推回 2 GiB（+4.34 MiB）。旧记录的 2.22 GiB 是重启前累积的背景内核池，不是索引器造成的持续增长——这与当时「无证据归因于索引器」的判断一致。门槛维持原样，不放宽。

- 门槛是项目自己设的保守线，不是物理限制；文档写「不放宽」，但用户已授权做风险取舍。
- 真实风险：全卷枚举期间若 minifilter/驱动层出现内核池持续增长，**结束用户态进程收不回来，只能重启**。
- 后续若在长时运行（非重启后）再次看到非分页池越过 2 GiB，按阶段 A 的逐批曲线先归因，再决定是否放宽。

## 4. 阶段 C：先接 `rs.exe`，不改 WinRust 源码

WinRust 的搜索核心是独立的 `plugins/rust-search`，不依赖其 shell/任务栏/资源管理器。只编译这个 crate，不装 WinRust 那一整套。

1. 管理员执行 `rs --install`：注册每盘一个 SYSTEM 计划任务并建索引。它用的 `FSCTL_ENUM_USN_DATA` + `FSCTL_READ_USN_JOURNAL` 本机可用；批量 `$MFT` / `QUERY_FILE_LAYOUT` 被第三方 minifilter 拦那两条它根本不走。
2. **必须照做**：`--install` 会把安装用户的 SID 传给服务（`--allow {sid}`），管道 ACL 只放 SYSTEM / Administrators / 该 SID。Flowtary 安装时也要传，否则普通用户进程打不开管道。
3. C++ 侧写一个薄管道客户端：管道名 `\\.\pipe\rs-search-C`，发一行查询词，读回换行分隔的路径，末尾去掉 `... N more` 行。协议比 Everything SDK 还简单，也没有 SDK 的全局状态互斥问题。
4. 接到 `Route::FlowtaryIndex` 的可用探测与查询分支；现有 `Route::Everything` 兜底原样留着（本机 Everything 索引库 82 MB、SDK 中文路径毫秒级，窄查询 15–30 ms，别丢）。
5. `rs.exe` 本身不碰 Windows Search；只有它的 installer 会关 WSearch。**Flowtary 不必关 WSearch**，让它继续做兜底，系统改动更小。
6. 快速验收：`rs --bench <词>` 会自扫一次全卷并输出初建耗时与索引条数，不装服务、不改系统——可用来单独量「这台机器扫完 C 卷到底多久、卡不卡」。

### 2026-12-08 阶段 C 实机结果

- **源码与构建**：`Lemxy/WinRust` @ `c46def6e`（2026-12-08），只编 `plugins/rust-search`；rustc 1.98.0，静态 CRT，产物 `rs.exe` 517,632 字节，SHA-256 `EC2BB953157F0248DA955A0CB3A48E6D4C331C1C06B9318B92A2B10B7C2A130D`。LICENSE 为 MIT OR Apache-2.0。
- **`rs --bench flowtary`**：全卷 `FSCTL_ENUM_USN_DATA` + 内存查询，296 命中，5 次查询 36.1–40.9 ms；没有触发任何系统改动。
- **`rs --install --allow <SID>`**：安装到 `C:\Program Files\rs-search\rs.exe`，注册 `rs-search-C` SYSTEM 任务（RunLevel Highest，开机启动），服务立刻拉起；管道 `\\.\pipe\rs-search-C` 就绪，安装用户 SID 可读写。证据：`logs/indexer/rs-install-20261208-233324/`（bench.log / install.log / tasks.json / query.log）。
- **Flowtary 客户端**：新增 `src/rs_search_client.{h,cpp}`。管道探测成功缓存 3 秒；查询按固定盘逐个连接，回复按 UTF-8 解码，`... N more` 忽略；`isFile` 与 `excludes` 在客户端过滤（folder 判定用并行 `GetFileAttributesW`，最多 4 线程）。路径片段查询（含 `\`/`/`）直接返回 -1，交回旧 GoZ 客户端/Everything 动作行。
- **单测**：`rs_search_client_test`（自建命名管道模拟服务端）覆盖不可用、UTF-8 中文、folder/file 过滤、`... more`、排除词、pathMode 回退，全绿；`search_policy_test`、`indexer_client_test` 同时通过。
- **真实服务冒烟**（非管理员进程）：`rsquery f flowtary` 77 命中 47–63 ms；`rsquery d flowtary` 23 命中 47 ms；`rsquery d 电烙铁` 1 命中 62–94 ms；`rsquery f search_refactor` 47 ms。
- **Flowtary 端到端**（`slint_text_probe` 直接投递输入文本，绕开键盘/IME）：
  - `d flowtary`：62–63 ms，20 行，top `C:\software\flowtary`
  - `d 电烙铁`：94 ms，1 行，top `C:\Users\user\Desktop\crawlbase\电烙铁`
  - `f search_refactor`：47 ms，1 行，top `...\docs\SEARCH_REFACTOR_TODO.md`

已知边界（阶段 C 接受，不阻塞）：

- rs 只在**文件名**上做大小写不敏感子串匹配：`ext:` / `dm:` 不存在；路径片段查询回退到其它后端；广义查询最多返回 100 条（服务端 `SHOW`），`d` 查询在客户端过滤，极端情况下会因前 100 条被文件占满而漏掉文件夹。
- `rs --serve` 的初建是**单进程无分批/无资源守卫**的一整轮 `scan()`；本机约 10 秒、索引常驻约 213 MB 工作集。阶段 D 才补分批、守卫与受控重建。
- Windows Search 未被改动；`Route::Everything` 与「无结果 → 用 Everything 搜索」动作行原样保留。

## 5. 阶段 D：是否把源码搬进 `indexer/`

验证通过后，如果要单一代码库：移植搜索核心约 400–500 行（`Index` / `records` / `scan` / `journal` / `tail` / `maintain` / `serve` / `pipe_security`），剥掉 rhai、ed25519、sha2 等无关依赖。搬进来的目的是加三样 WinRust 没有的东西：

- **分批限速**：阶段 A 的游标续跑模式，禁止一次性整卷重建。
- **整机资源守卫**：Flowtary 已有六项采样器，WinRust 没有。
- **断档受控重建**：WinRust 的 `maintain` 在 journal 断档时自动全表重建（循环）；这里必须改成可暂停、可取消、按游标推进。

边界：
- `indexer/` 现有 GoZ 原型与 WinRust 索引格式不兼容，不要混用。可让 GoZ 继续管 workshop 专用 posting，WinRust 核心管通用全盘索引。
- WinRust 在 `$I30` journal 不存在时会 `FSCTL_CREATE_USN_JOURNAL` 建 32 MB（改卷状态）。本机 C 卷应已有，部署前确认。
- 一个 FRN 只存一个名字、硬链接别名丢弃——已豁免。
- `ext:` / `dm:` 之类的查询语法 WinRust 没有；如要补，属于额外工作，不算在「Everything 级别」的基线里。

### 2026-12-09 阶段 D 落地结果

代码：`indexer/src/rs_core.rs`（WinRust core 移植）+ `indexer/src/main.rs` 的 `serve-rs` 子命令；详细设计、证据与运行方式见 `RS_CORE_PORT.md`。

- **分批**：默认 200k 条/批 + 100 ms 批间；每批落 `index-C.partial.bin` + `index-C.partial.usn`。
- **续跑**：partial 5,287,352 条 / 游标 5,440,758，续跑 3.80 s 完成到 5,605,095 条。
- **守卫**：扫描专用预算（pages input 10k→100k、disk busy 90→95、paged growth 256→768 MiB）；`metrics.rs` 修正 baseline 样本不计 growth 违例。全新扫描 5,605,153 条 / 21.7 s / 27 检查点，守卫 30 样本仅 1 次孤立违例，句柄与内核池无增长。
- **受控重建**：tail 失败后旧索引继续服务，新索引分批重建完成后原子替换；重建失败保留 partial 60 s 后继续。
- **协议**：管道名/查询格式/`RSIDX001` 快照与 rs.exe 完全兼容，Flowtary 客户端零改动；用 `tools/rs_core_switch.ps1` 可逆切换验证了查询（32–94 ms）与 USN 新建/改名/删除（31 ms 级）。
- **未切生产**：生产仍是 `rs.exe`。`serve-rs` 已验证，但阶段 E（长时间/重启/断档曲线）未做，切换需要显式安装决策。

### 2026-12-09 阶段 E 起步：生产 rs 服务的 90 秒 idle + 增量曲线

运行目录 `logs/indexer/rs-soak-20261209-012836/`。生产 `rs-search-C` 服务常驻，期间做了 20 轮「新建文件 → 等 1.2 s → `rsquery` 命中 → 删除」，查询 31–63 ms（首次被同名旧结果放大，后续每轮精确 1 命中）；90 秒整机采样 92 个样、计数器错误 0：

- System 句柄 10,928 → 10,934（+6）
- 非分页池 1,062,641,664 → 1,057,968,128（−4.5 MiB）
- 分页池 1,550,848,000 → 1,539,657,728（−10.7 MiB）
- 提交量 +157 MiB（含后台活动），最低可用内存 11.5 GiB
- 整机 CPU 均值 4.0%，磁盘 busy 均值 2.9%

服务进程：工作集 209 MB、句柄 112，churn 前后不变。重启恢复已经覆盖：`rs_core_switch.ps1 -Mode off` 多次停止/启动 `rs-search-C`，管道恢复后查询正常。

仍未做：长时（数小时/数天）、人为 journal 断档、批量变更（数万文件）与重启后首次全量。这些需要单独授权窗口。

## 6. 明确不做的事

- 不做一次性整卷采集、不跑 VHD 那套前置验证（功能闭环与硬链接审计已豁免，VHD 不再是前置条件）。
- 不主动提权、不接管 GUI、不自动截图；阶段 A 由用户双击 bat 并点 UAC。
- 不把 `fd` 目录遍历或 Windows Search 当成「全盘索引」的替代实现；现阶段 Everything SDK 兜底是临时方案，不是终点。
- 不因为 WinRust 在别人机器上「45 ms / 53 MB」的一次测量就跳过本机验收。

## 7. 相关文档

- `SEARCH_ENGINE_SELECTION.md` — 选型历史、批量通道被拦的实测证据（其中「硬链接不能静默丢」和「门槛不可放宽」已被本文 §0 覆盖）
- `EVERYTHING_FALLBACK.md` — 当前 1.3.46 的路由与 Everything SDK 实测
- `SEARCH_RESOURCE_ARCHITECTURE.md` — 旧 `fd` 三路重叠如何把机器跑满、验收口径
- `INDEXER_HOST_VALIDATION.md` — 本机基线、门槛、4 页 USN 探测数据
- `tools/usn_cursor_probe.ps1` / `tools/run_usn_cursor_probe.bat` — 阶段 A 的交付物
