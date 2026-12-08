# WinRust 搜索核心移植（阶段 D，2026-12-09）

结论：`indexer/` 里已经有了可运行的自有搜索服务 `flowtary-indexer serve-rs`，协议与 WinRust `rs --serve` 相同，Flowtary 的 `src/rs_search_client.cpp` 不需要任何改动。实机完成：全量分批扫描、断点续跑、资源守卫、USN 增量、管道查询、Flowtary 端到端。**生产仍由 `rs.exe` 服务提供查询**，没有自动切换；切换/回滚脚本已经准备好。

## 1. 来源与边界

- 上游：`Lemxy/WinRust` @ `c46def6e`（2026-12-08），`plugins/rust-search/src/main.rs`，MIT OR Apache-2.0。移植文件 `indexer/src/rs_core.rs` 头部保留原版权声明。
- 保留：紧凑 `Index`（每 FRN 一个槽 + 名称 arena）、`RSIDX001` 快照格式、`FSCTL_ENUM_USN_DATA` / `FSCTL_READ_USN_JOURNAL`、`\\.\pipe\rs-search-<盘>` 一行查询/换行路径协议、`--allow <SID>` 管道 ACL。
- 不保留：rhai / ed25519 / sha2 等与搜索无关的依赖；一次性无上限扫描；断档后无限循环全表重建。
- 与现有 GoZ 原型的关系：互不混用。GoZ 继续管 workshop 专用快照；`serve-rs` 管通用全盘名称索引。两者都挂在 `Route::FlowtaryIndex` 下，客户端先查管道、失败再回退 GoZ。

## 2. 新增的本地能力

### 分批与断点

- 每批默认 200,000 条（`--batch-records 10000..1000000`），批间默认 100 ms（`--batch-gap-ms`）。
- 每批把「当前完整 Index + 游标」写入 `index-<盘>.partial.bin`（同 `RSIDX001` 格式，`usn` 字段存游标），旁边 `index-<盘>.partial.usn` 存**扫描开始前的 journal USN**。
- 续跑时同时校验 partial 的 journal ID 与 sidecar USN；journal 已卷过或 ID 不符就丢弃 partial 重新扫。
- 扫描完成后写 `index-<盘>.bin`（`usn` = 扫描前 NextUsn），删除 partial；后续增量从这个 USN 开始，因此扫描期间的变更会被 journal 补上。

### 整机资源守卫

- 复用 `metrics::Recorder::start_guarded`：1 秒采样六项整机计数器，`policy::Budget` 连续 3 次违例或触发硬下限时取消扫描。
- 扫描专用预算在默认值上只放宽三项，并写明理由：
  - `maximum_pages_input_per_s` 默认 10,000 → **100,000**：MFT/USN 全量扫描在本机实测 20k–45k pages/s，10k 会把每次扫描都取消。
  - `maximum_disk_busy_percent` 90 → **95**：批量快照写入会短暂打满磁盘。
  - `maximum_paged_growth_bytes` 256 MiB → **768 MiB**：`BufWriter` 写 200 MB 级快照会进文件缓存；分页池可回收，非分页池/提交/句柄/内存下限保持保守值。
- 同时修正了 `metrics.rs` 的一个通用缺陷：**baseline 样本不再计入 growth 违例**。baseline 的 CPU/磁盘/分页速率计数器本来就不可用，之前会白占一次「连续 3 次」名额。
- 守卫取消后 partial 已落盘；`serve-rs` 每 60 秒重试，从游标继续，不重启进程、不整盘重来。

### 断档受控重建

- `tail()` 返回错误（journal 回绕/重建/卷重挂）后，`maintain` 启动受控重建：同样的分批 + 守卫 + partial 续跑。
- 重建期间旧 Index 继续在 `Mutex<Shared>` 里回答查询；新 Index 完成并发布后才原子替换，查询不会看到半成品。
- 重建成功写完整快照并删除 partial；失败则保留 partial，60 秒后继续。

## 3. 实机证据

### 3.1 单元测试

`cd indexer && cargo test --release`：**50 passed, 0 failed**，其中新增 `rs_core::tests::{snapshot_roundtrip_and_query, corrupt_snapshot_is_rejected}`。

### 3.2 全新全量扫描（`--scan-only`）

运行目录 `logs/indexer/rs-scan-20261209-011103/`（管理员会话，一次 UAC）：

| 项 | 值 |
| :--- | :--- |
| 索引条目 | **5,605,153** |
| 扫描耗时 | **21.74 s**（整轮 26.13 s，含 3 s preflight + 2 s cooldown） |
| 检查点 | **27** 次（200k 条/次） |
| 守卫样本 / 违例 | 30 / 1（孤立一次，未连续，未取消） |
| System 句柄 first→last | 10,988 → 10,965 |
| 非分页池 first→last | 1,035,067,392 → 1,023,369,216（下降） |
| 进程私有峰值 | 325 MB |
| 快照 | 217,295,918 B，partial 已删除 |

调参前的两次取消也保留为证据：第一次 810k 条因 `pages_input` 10k 阈值取消；第二次 5.29M 条因分页池 256 MiB 阈值取消。两者都正确保存了 partial，没有丢失进度。

### 3.3 断点续跑

复用同一运行目录（`rs-scan-20261209-005621`）：partial 5,287,352 条 / 游标 5,440,758，续跑 **3.80 s** 完成到 5,605,095 条，partial 删除，守卫 12 样本 0 违例。

### 3.4 管道与增量

- 用 `tools/rs_core_switch.ps1 -Mode on` 把 `rs-search-C` 临时换成 `flowtary-indexer serve-rs`；服务加载 rs 已保存索引 **5,605,141** 条，管道就绪。
- `build/rsquery.exe`：`f flowtary` 78 命中 47 ms；`d 电烙铁` 1 命中 79 ms；`f search_refactor` 47 ms。
- Flowtary 1.3.47 端到端：`f search_refactor` 32 ms / 1 行，`d 电烙铁` 94 ms / 1 行，日志层 `[FTI]`。
- USN 增量（同一服务进程）：新建文件 2 秒后可查（31 ms）；改名后新名字可查；删除后 2 秒内 0 命中。
- 测完 `-Mode off` 恢复 WinRust `rs-search-C`，`rsquery` 再次可用。

## 4. 运行与切换

```text
# 一次性扫描（写快照后退出，不开管道）
flowtary-indexer serve-rs --drive C --scan-only --snapshot-dir <目录> --metrics-dir <目录> --log <日志>

# 常驻服务（与 rs --serve 同样的管道名）
flowtary-indexer serve-rs --drive C --allow S-1-5-... --batch-records 200000 --batch-gap-ms 100

# 可逆切换（管理员、一次 UAC；off 会恢复 rs-search-C）
tools/run_rs_core_switch.bat on
tools/run_rs_core_switch.bat off

# 全新/续跑扫描验收
tools/run_rs_scan_test.bat
tools/run_rs_scan_test.bat "C:\...\logs\indexer\rs-scan-<时间戳>"
```

`--isolated-pipe` 会把管道名改成 `rs-search-<盘>-isolated`，可在不碰生产管道的情况下起第二个实例。

## 5. 未做 / 下一步

- **没有自动把生产服务换成 `serve-rs`**：需要一次显式的安装决策（复制到 `C:\Program Files\`、注册 SYSTEM 任务、停用 `rs-search-*`），以及阶段 E 的整机曲线。当前生产仍是 `rs.exe`，回滚路径就是 `rs_core_switch.ps1 -Mode off`。
- journal 断档重建只验证了正常增量和代码路径，没有人为删除/重建 USN journal 去强制断档（会改卷状态，留给授权窗口）。
- 一个 FRN 只存一个名字、硬链接别名丢弃——沿用已豁免的设定。
- `ext:` / `dm:` 等查询语法仍不存在；`d` 查询的文件夹过滤在客户端做，极端情况下受服务端前 100 条限制。
- 长时运行（数天）/重启恢复 / 批量变更的六项曲线属于阶段 E。

## 6. 2026-12-09 追加：Everything SDK 依赖已剥离（1.3.49）

`Route::FlowtaryIndex` 成为唯一自动文件搜索后端，Everything 从自动路由中移除；只保留无结果时的动作行 `Everything.exe -s <词>`。因此 `rs_search_client` 的"Everything 兜底保留"现在指**手动动作行**，不是 SDK 查询后端。细节见 `EVERYTHING_FALLBACK.md` 末尾。
