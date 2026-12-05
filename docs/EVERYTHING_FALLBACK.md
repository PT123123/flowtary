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

- 新模块 `src/everything_client.{h,cpp}`：动态加载 `Everything64.dll`（随包放 `vendor/everything/`），只用 `Everything_SetSearchW / QueryW` 等官方查询 API；**不建索引、不枚举目录、不启动任何外部进程**。没装 Everything 时只是一次干净的「不可用」，不会崩溃。
- SDK 是全局状态，`SetSearch/Query` 无每查询参数，所有导出调用在模块内部互斥。
- `folder:` / `file:` 过滤、`!` 排除走 Everything 原生语法；特殊字符加引号当字面量。结果复用现有 `g.dfBaseRows` 渲染、自学习、权重链路，不动上层逻辑。
- `Route::Everything` 在 `search_policy.h` 中实现上述优先级；单元测试覆盖「自建可用时绝不选 Everything」。
- **前提**：Everything 1.4 的 SDK 靠用户会话里的 IPC 窗口通信。本机只有 Session 0 的 SYSTEM 服务时 SDK 报 `err=7`（INVALIDCALL），兜底自动失效。需要用户会话里有一个后台客户端：

  ```
  "C:\Program Files\Everything\Everything.exe" -startup
  ```

  `-startup` 不弹窗口、只有托盘图标。Flowtary **不会**偷偷替用户启动第三方进程（失败时 UI 提示「Everything 查询失败；请确认客户端已启动」）。

## 验证记录

- `existing_index_search_test` / `search_policy_test` 全绿；路由优先级断言通过。
- `everything_client_test` 实测：`d 电烙铁` 返回 `C:\Users\user\Desktop\crawlbase\电烙铁`；`file:` 模式正确排除文件夹；中文路径 UTF-16 完整（`7535 70D9 94C1` = 电烙铁）。
- 版本 1.3.42，只做 x64 增量构建。

## 后续

自建索引一旦能产出有效 `index-C.fti`，`SelectRoute` 会自然回到 `FlowtaryIndex`，Everything 通道自动退场，无需改 UI 或查询链路。是否移除这个兜底，等自建索引通过 `INDEXER_HOST_VALIDATION.md` 的整机门槛后再评估。
