# Everything 兜底通道：为什么又引入（2026-12-05）

## 结论先说

Everything **不是**重新成为主后端，只是在 Flowtary 自建索引尚不可用时做兜底。优先级被钉死为：

```
自建 Flowtary 索引  >  Everything（仅自建不可用）  >  Windows Search
```

`DfBackend=2`（仅 Windows Search）不受影响，仍强制走 Windows Search。用户明确要求：「只在我目前的索引未弄到的时候才走 everything 通道」。

## 为什么需要兜底

### 1. 自建索引目前在生产上不可用

2026-10-24 的 `c054769` 移除了 Everything 主链路，改用自建 d/f 索引（fd 建库 + 磁盘缓存 + fd 现查 + Windows Search 兜底），方向是摆脱外部依赖。此后索引器演进到 GoZ 原型（`indexer/`，见 `SEARCH_ENGINE_SELECTION.md`），但截至 2026-12-05 的真实状态是：

- `%LOCALAPPDATA%\Flowtary\index-C.fti` 新版快照不存在，目录里只剩 2026-11-03 的旧 `diskindex.dat` / `memindex.dat`；
- 没有 indexer 进程，也没有 `\\.\pipe\Flowtary.Indexer.v1` 管道；
- 注册表 `IndexDirs` 只有 `C:\workshop` 和 `C:\software`；
- 因此 `DfBackend=0`（自动）探测到 `FlowtaryIndexAvailable() == false`，退回 Windows Search。

### 2. Windows Search 有覆盖盲区，且中文不可靠

本机实测（`build/wsquery.exe`）：

| 查询 | Windows Search 结果 |
|---|---|
| `-d 电烙铁` | 0 条 |
| `-d crawlbase` | 0 条 |
| `-d Flowtary` | 2 条（`C:\workshop\Flowtary-*`） |
| `-d Desktop` | 37 条 |

而磁盘上确实存在 `C:\Users\user\Desktop\crawlbase\电烙铁`（全盘扫描确认唯一同名目录）。也就是说：`d 电烙铁` **搜索正常触发了**，但后端返回空，不是 UI/前缀的问题。`crawlbase` 既不在 `IndexDirs`，也不在 Windows Search 索引范围内。

### 3. 短期修不通自建索引

`SEARCH_ENGINE_SELECTION.md` 记录了本机取数通道的硬约束：C: 上 `FSCTL_QUERY_FILE_LAYOUT` 返回 error 50、`$MFT` 直读返回 error 5（sysdiag/lrtp/LnvMSRIO 等 minifilter 拦批量通道），生产 C 卷全量采集未授权。而且 GoZ 原型没有 `build-snapshot` 之类的建库命令、服务只做只读查询、没有常驻 USN 增量。要让它达到 Everything 性能，得改 native 取数 + 开放生产采集 + 写常驻增量服务，工作量极大且本机未验证。

### 4. Everything 在本机其实是能用的（旧结论需要更正）

`SEARCH_ENGINE_SELECTION.md` 第 46 行曾写「Everything 在本机同样撞墙」。这句话针对的是**原始 FSCTL 批量通道**（QUERY_FILE_LAYOUT / $MFT 直读），不是 Everything 自身的驱动 + 索引查询路径。2026-12-05 复核发现：

- Everything 1.4.1.1032 已安装，SYSTEM 服务 Running/Automatic；
- `C:\Users\user\AppData\Local\Everything\Everything.db` 约 82 MB，是全卷 NTFS/USN 索引；
- 官方 SDK（`Everything64.dll`）实测能查到 `C:\Users\user\Desktop\crawlbase\电烙铁`，中文路径 UTF-16 完整，毫秒级。

既然别人已经把 MFT/USN 索引建好、还带中文和拼音匹配，在自建索引缺位期间复用它，是实现「Everything 级性能」最短、风险最低的路。这不是放弃自建方向，而是给尚未完工的自建索引留一个体面的过渡。

## 接入方式与边界

- 新模块 `src/everything_client.{h,cpp}`：动态加载 `Everything64.dll`（随包放 `vendor/everything/`），只用 `Everything_SetSearchW / QueryW` 等官方查询 API；**不建索引、不枚举目录**。自动路由探测不会启动外部进程；只有用户明确点了下面的动作行才会拉起后台客户端。没装 Everything 时只是一次干净的「不可用」，不会崩溃。
- SDK 是全局状态，`SetSearch/Query` 无每查询参数，所有导出调用在模块内部互斥。
- `folder:` / `file:` 过滤、`!` 排除走 Everything 原生语法；特殊字符加引号当字面量。结果复用现有 `g.dfBaseRows` 渲染、自学习、权重链路，不动上层逻辑。
- `Route::Everything` 在 `search_policy.h` 中实现上述优先级；单元测试覆盖「自建可用时绝不选 Everything」。
- **前提**：Everything 1.4 的 SDK 靠用户会话里的 IPC 窗口通信。本机只有 Session 0 的 SYSTEM 服务时 SDK 报 `err=7`（INVALIDCALL），兜底自动失效。需要用户会话里有一个后台客户端：

  ```
  "C:\Program Files\Everything\Everything.exe" -startup
  ```

  `-startup` 不弹窗口、只有托盘图标。Flowtary **不会**在自动路由里偷偷启动第三方进程。

## 无结果时的交互（1.3.43 加入，1.3.44 修正等待）

用户反馈：本机只有 SYSTEM 服务时，自动兜底因 IPC 不可用而失效；而且慢后端可能要十几秒
才返回空结果，用户等不及就切走了，回来也看不出到底有没有启动；同时 Everything 自己的窗口
搜索是秒出的。1.3.44 按这个反馈把「等待」整段拿掉：

1. **入口立刻出现**：`d/f` 查询一派发就渲染首屏（不等慢后端返回）。只要当前走的是慢后端
   且暂无命中，就显示可回车/点击的动作行「回车：用 Everything 搜索「关键词」」。
   显式 `DfBackend=2`（仅 Windows Search）不显示；已经走 Everything 不重复显示。
2. **触发零等待**：
   - SDK 已就绪（用户会话客户端在跑）→ 直接走 SDK，Flowtary 内出结果（毫秒级）。
   - SDK 不就绪 → 立刻 `ShellExecute("Everything.exe -s <词>")` 打开它自己的搜索窗口。
     **不再拉 `-startup` 后等 3 秒**：窗口可见就是「真的启动了」的确认，用户能直接看到结果，
     而且这个窗口同时注册了 IPC，之后的 d/f 会自动走 SDK 在 Flowtary 内出结果。
3. Flowtary 侧同时留一条明确状态提示「已在 Everything 搜索窗口打开」+ 轻量 toast，
   解决「切回来不知道启动了没」的问题。
4. 回车触发时 `++g.dfGen` 会取消仍在慢跑的 Windows Search，不会两套结果打架。
5. 没装 Everything 时动作行不出现；该动作行不记权重、不自学习、不关窗。

这样保留了「自建索引优先」的原则：Everything 通道必须由用户在搜不到时主动选择，而不是抢在主后端前面。

## 为什么曾经比 Everything 本体慢（1.3.46 修复）

用户反馈 Flowtary 里的 Everything 搜索比直接开 Everything 窗口慢得多。实测定位出三个来源：

1. **探活用空查询（最大头）**：`EverythingAvailable()` 原来发空搜索让 SDK 走一遍 IPC。
   空查询会令 Everything 物化**全盘匹配集**（数百万条），冷态一次 5–6 秒；
   而任何窄词查询只有 15–30ms。这个探活在每次 `d/f` 路由判定时都跑一遍，
   等于每次搜索先白付几秒。修复：探活词换成必然无命中的
   `Flowtary IPC probe Zq7Xw2`（服务端零成本应答，只验证 IPC 往返）。
2. **探活缓存时间戳 bug**：缓存写入的是「查询开始时」的时间戳，探活耗时 5s 后
   缓存刚写完就「过期」，等于没有缓存。修复：写缓存那一刻取 `Clock::now()`。
3. **防抖 120ms 是给 Windows Search 准备的**：Everything 单次查询只有 ~20ms，
   120ms 纯属等待。修复：上一轮路由是 Everything 时防抖缩到 30ms
   （`kDebounceFastMs`），第一次查询后自动加速。

修复后实测（部署目录 DLL + 用户会话客户端）：探活首查 57.8ms、缓存命中 0ms、
窄查询 14.8–28.3ms。每次按键的感知延迟 ≈ 30ms 防抖 + 15–30ms 查询。

另附 SDK 参数矩阵结论：`SetMax`（20 vs 200）、`SetSort`（有无）、请求位（名称 vs 全路径）
对耗时都无影响——IPC 往返的固定底价 ~15ms，与结果量无关。`file:`/`folder:` 前缀
改在服务端过滤（1.3.46），避免另一类结果吃掉 max 预算。

## 验证记录

- `existing_index_search_test` / `search_policy_test` 全绿；路由优先级断言通过。
- `everything_client_test` 实测：`d 电烙铁` 返回 `C:\Users\user\Desktop\crawlbase\电烙铁`；`file:` 模式正确排除文件夹；中文路径 UTF-16 完整（`7535 70D9 94C1` = 电烙铁）。
- 1.3.43 曾验证按需 `-startup` + 等 3 秒能通，但用户实测等待不可接受，1.3.44 已移除该等待。
- 1.3.46：修复探活空查询（冷态 5–6s）与缓存时间戳 bug 后，探活首查 57.8ms、缓存命中 0ms、
  `folder:电烙铁`（索引目录外）精确命中 14.8ms、`file: Everything.exe` 28.3ms。
- 版本 1.3.46，只做 x64 增量构建。`-s` GUI 兜底按官方文档实现，
  未自动弹窗做 GUI 自测（用户边界：不主动接管图形界面）。

## 后续

自建索引一旦能产出有效 `index-C.fti`，`SelectRoute` 会自然回到 `FlowtaryIndex`，Everything 通道自动退场，无需改 UI 或查询链路。是否移除这个兜底，等自建索引通过 `INDEXER_HOST_VALIDATION.md` 的整机门槛后再评估。

## 2026-12-08：自建索引换成 WinRust `rs --serve`（1.3.47）

`Route::FlowtaryIndex` 现在优先查 WinRust rust-search 的 SYSTEM 管道 `\.\pipe\rs-search-C`（`src/rs_search_client.cpp`），旧 GoZ 快照客户端保留为第二选择；管道不在或查询是路径片段时仍会回退。Everything 的优先级与交互完全没变：

- 自建索引（rs 管道 / GoZ 快照）可用 → 不探测也不走 Everything；
- 自建索引不可用 → `Route::Everything` 兜底照旧；
- 自建索引可用但无结果 → 仍然显示「回车：用 Everything 搜索」动作行。

因此 `EVERYTHING_FALLBACK.md` 上面记录的路由、探活与 `-s` 窗口兜底继续有效；只是「自建索引」这一格的实现从 GoZ 快照换成了 rs 管道。测量与安装记录见 `SEARCH_REFACTOR_TODO.md` 阶段 C。

## 2026-12-09（1.3.49）：剥离 SDK 依赖，Everything 只剩「按需打开窗口」

自建索引（`rs-search` 管道 / GoZ 快照）已经稳定承担 d/f 主查询后，Flowtary 把 Everything 从"后端"降为"外部动作"：

- **删掉** `Everything64.dll` 动态加载、`EverythingAvailable()`、`EverythingQuery()`、`src/main.cpp` 里的 `Route::Everything` 查询分支和 SDK 探活；CMake 不再随包复制 DLL，`SelectRoute` 也不再接受/返回 Everything。
- **保留** `EverythingInstalled()`（注册表/Program Files 探测）和 `LaunchEverythingSearch()`：无结果时仍显示「回车：用 Everything 搜索「词」」动作行，回车/点击只做 `Everything.exe -s <词>`，结果在 Everything 自己的窗口里看。
- **不再要求**用户会话里常驻 Everything 客户端；因此不需要为 Flowtary 的兜底常驻一个 300 MB 级的进程。动作行是手动、按需的，关掉窗口后它的内存由用户自己决定是否保留。
- **Windows Search 未动**，仍是自建索引不可用时的自动后端；`DfBackend=2`（仅 Windows Search）行为不变。

内存对照（本机实测）：

| 状态 | Everything 用户客户端 | rs.exe（SYSTEM） |
| :--- | :--- | :--- |
| 剥离前（`-startup` 常驻、无窗口） | 工作集 290.6 MB / 私有 317.6 MB | 工作集 ~209 MB |
| 剥离后（客户端退出、只有动作行） | 0（需要时手动启动） | 工作集 ~209 MB |

剥离后 Flowtary 的自动路由只有：自建索引 > Windows Search；Everything 动作行仅在无结果时出现。要恢复 SDK 兜底，需要把 `everything_client.{h,cpp}` 的 SDK 段、`Route::Everything` 自动分支、CMake DLL 复制和对应测试一起加回。
