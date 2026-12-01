> 搜索资源安全修复：旧版 `fd.exe` 全盘遍历、自建索引和全盘目录监听已移除。d/f 已接入 Flowtary 快照查询；快照生成仍未开放，自动模式在快照缺失时使用 Windows Search。MFT/USN 初建仍需完成真实卷完整性与整机资源验收。方案与门槛见 [搜索资源与索引架构方案](docs/SEARCH_RESOURCE_ARCHITECTURE.md)，当前离线六项整机实测见 [索引离线评测](docs/INDEXER_OFFLINE_MEASUREMENTS.md)。

# Flowtary — Windows 极简全局搜索启动器

Win11 原生轻量全局启动工具（类 Listary / FlowLauncher 功能阉割版）。纯 Win32 + GDI 自绘，
零第三方依赖，C++17 单文件实现（`src/main.cpp` 约 1000 行）。

- **唤醒**：全局热键（Alt+Space，被占用时自动降级 Alt+Q / Ctrl+Alt+Space），居中弹出
  黑底白字圆角输入框；再次按下 / 失焦 / `Esc` / 托盘左键 自动隐藏
- **体积目标**：exe ≤ 1MB，稳态内存 ≤ 10MB，唤醒响应毫秒级
- **交互**：`↑`/`↓` 或鼠标悬停选择，回车或单击执行；输入框为自绘实现（支持中文 IME、
  左右/Home/End 编辑、Ctrl+V/C）

## 指令表

| 输入 | 行为 |
| :--- | :--- |
| `f {关键词}` | 只搜本地**文件**（多词 AND、子串匹配），回车直接打开 |
| `d {关键词}` | 只搜**文件夹**，回车在资源管理器打开 |
| （`f`/`d` 兜底） | 按名字搜不到任何结果时，自动改按**整条路径**逐词再搜一次，如 `d aw-qtui software` 命中 `C:\software\aw-qtui` |
| （自学习） | 用 `f`/`d` 搜开（或普通搜索打开程序）并**成功打开**过的条目自动记忆（在 `%APPDATA%\Flowtary\learned` 生成 `.lnk` 快捷方式），下次搜同词/前缀词时直接**置顶**，exe 优先、长期保留；参数见设置 `自学习` 页 |
| （排除语法 `-关键词`） | 任意搜索输入里，**以 `-` 开头的词**表示「从结果中排除含该词的项目」，可与正向词混用：`chrome -portable`、`f 报告 -草稿`、`空格 w 浏览器 -无痕`。程序与 d/f 文件搜索按名称/路径文本匹配；权重与自学习的记录 key 只取剥离排除词后的正向词 |
| `bd {q}` | 百度 `https://www.baidu.com/#ie=UTF-8&wd={q}` |
| `bili {q}` | B站 `https://search.bilibili.com/all?keyword={q}` |
| `xhs {q}` | 小红书 `https://www.xiaohongshu.com/search_result?keyword={q}` |
| `zhihu {q}` | 知乎 `https://www.zhihu.com/search?q={q}` |
| `douban {q}` | 豆瓣 `https://www.douban.com/search?q={q}` |
| `gh {q}` | GitHub `https://github.com/search?q={q}` |
| `google {q}` | Google `https://www.google.com/search?q={q}` |
| `x {q}` | X（原 Twitter）`https://x.com/search?q={q}` |
| `空格 top` | 置顶/取消置顶当前窗口（切换「唤醒前的前台窗口」置顶，在目标窗口位置弹出轻量提示；需在设置「命令」中开启，默认开） |
| `空格 cmd 命令` | 执行 Shell 命令（等价于原 `> 命令`）；需在设置「命令」中开启，默认开 |
| `空格 w 关键词` | 切换/关闭/结束窗口（等价于原 `< 关键词`）；需在设置「命令」中开启，默认开 |
| `空格 ss` | 截图（调用同目录 ScreenCapture.exe）；需在设置「命令」中开启，默认开 |
| `空格 ss pin` | 截图 + 贴图/标注（截图后直接进入钉图编辑窗口） |
| `空格 ss ocr` | 文字识别（框选区域后 OCR 提取文字，需 ImageReader.exe） |
| 其他任意输入 | 程序搜索（见下），回车启动 |
| **一键组关键字** | 整串精确命中「启动组 / 关闭组」关键字时，结果最前面出现 `一键启动：xxx` / `一键关闭：xxx`，回车即执行（详见「一键」Tab） |

> 上表中的网页跳转规则全部可在「托盘右键 → 设置」的规则编辑器中增删改（见下）。

## 托盘与设置

- **托盘图标**：**启动优先创建托盘**——先注册热键并让托盘图标就位，再把较慢的程序扫描放到
  **工作线程**，因此开机后托盘立刻可用且**始终可响应**。左键单击 = 唤出/隐藏输入框。
  - **鼠标悬浮提示（tooltip）**：`Flowtary — <热键名> 唤出`（启动中为 `正在启动中…`、
    未开热键为 `左键点击唤出`）后**统一追加版本号** ` v<FT_VER_DOT>`（如 ` v1.1.18.10`），
    文案随状态/热键变化经 `TrayUpdateTip()` 实时刷新。
  - 右键菜单（就绪后）：`设置`、`刷新缓存`（重新扫描已装软件，弹气泡提示已索引数量）、`退出`
  - **启动未完成时**右键照样弹出菜单（有响应），但只显示灰色的 `正在启动中…` 与 `退出`；
    此时托盘提示文案为 `Flowtary — 正在启动中…`，输入框内搜索显示 `正在启动中…`；
    扫描完成后自动切回 `Flowtary — {热键} 唤出`
  - 扫描在工作线程进行，结果经 `WM_APP_PROGRAMS_READY` 交回主线程接管，不与搜索并发读写
  Explorer 重启后自动恢复图标（监听 `TaskbarCreated`）。
- **结果项右键菜单**（选中某行后右键 / 上下文操作）：`打开`、`打开所在文件夹`、`以管理员模式打开`
  （仅文件 / 程序类结果显示，调用 UAC 提权后以管理员身份启动）、`复制路径`（网页结果为 `复制链接`）。
- **设置窗口**（右键托盘 → 设置，黑暗模式自绘，与主界面同风格，**可拖动边框调整大小**，
  最小 `560×430` 逻辑像素）：
  - 左侧 **Tab 栏**：`常规` / `网页规则` / `主题` / `一键` / `搜索权重` / `排除路径` / `索引目录` /
    `Shell 与窗口` / `命令` / `截图工具` / `自学习` / `搜索历史`。点击切换，关闭窗口后仍记住上次停留的 Tab；
    侧栏顶部有 `Flowtary` 品牌标题，激活页用主题强调色 + 左侧竖条高亮。
  - `常规` 页：
    - `开机自动启动`：勾选后写 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\Flowtary`，
      取消则删除该值。主程序每次启动还会把这条值**对齐到当前正在跑的 exe**——部署目录带版本号
      （`Flowtary-<版本>\flowtary-<版本>.exe`），发新版后不必再进设置页点保存；自启没开时不碰注册表
    - `结果项快捷键`：下拉选择结果列表中「每行右侧徽章 + 对应 `Alt+` 快捷打开」的方案，**默认 `Alt + 数字`**：
      - `Alt + 数字（1–9,0）`：按结果优先级自上而下分配 `1`/`2`…`0`，`1` = 列表最高优先级项（主键盘或数字小键盘均可）
      - `Alt + 字母（A–J）`：按结果优先级自上而下分配 `A`/`B`…`J`
      - `关闭`：不显示徽章、不绑定快捷打开
      - **最高优先级**：输入框聚焦时，所选方案独占执行；本软件自带的启动热键
        `Alt+Space`/`Alt+Q`/`Ctrl+Alt+Space` 同时被临时屏蔽（不再误隐藏窗口）。
        其它 `Alt+` 组合（如 `Alt+F4`、`Alt+字母`）不拦截，按系统默认行为处理（例如 `Alt+F4` 仍可关闭程序）。
      - 存 `HKCU\Software\Flowtary\HotkeyMode`（`0`=数字 / `1`=字母 / `2`=关闭），旧 `HotkeyLetters` 键兼容读取。
    - `唤醒位置`：屏幕居中 / 跟随鼠标（存 `HKCU\Software\Flowtary\CenterWake`）
    - `文件对话框跳转`：在系统标准文件对话框中直接用 Flowtary 定位/跳转到某个文件夹（类 Listary
      Quick-Switch），**默认勾选**。勾选状态存 `HKCU\Software\Flowtary\FileDlgJump`（`1`=开 / `0`=关，
      缺省为开）；取消则不再劫持文件对话框。**本项已从托盘右键菜单移除，仅在此设置页调整**。
      实现上全局钩子会把 `filedlg_hook64.dll`/`filedlg_hook32.dll` 映射进几乎所有 GUI 进程，导致安装
      目录里的这两个文件在退出前无法删除。为此实际加载的是版本化副本
      `%LOCALAPPDATA%\Flowtary\hooks\filedlg_hook64_<版本号>.dll`（32 位副本路径由命令行传给
      `filedlg_agent32.exe`），安装目录的 .dll 只作拷贝源、永不被加载，因此部署时可直接覆盖；
      旧版本副本在每次启动时尽力清理（仍被占用的留到下次）
    - `命令` 页（新增）：集中管理输入框命令开关，以下三种命令**均需在前面加一个空格键触发**：
      - `top 命令`：勾选后输入 `空格 top` 回车，对「唤醒前的前台窗口」切换置顶/取消置顶（`WS_EX_TOPMOST`），
        结果在目标窗口位置弹出快速消失的轻量提示「已置顶/取消置顶」；**默认勾选**。存 `HKCU\Software\Flowtary\TopCmd`（`1`=开 / `0`=关）
      - `cmd 命令`：勾选后输入 `空格 cmd 命令` 执行 Shell 命令（等价于原 `> 命令`）；**默认勾选**。存 `HKCU\Software\Flowtary\CmdCmd`
      - `w 命令`：勾选后输入 `空格 w 关键词` 切换/关闭/结束窗口（等价于原 `< 关键词`）；**默认勾选**。存 `HKCU\Software\Flowtary\WinCmd`
  - `网页规则` 页：
    - `网页搜索规则`：多行编辑器，保存所有网页跳转规则，每行一条
      `前缀 空格 链接模板`（`{q}` 为关键词占位符，如 `bing https://www.bing.com/search?q={q}`）；
      `#` 开头为注释，重复前缀取第一条；「恢复默认」一键还原内置规则。
      存 `HKCU\Software\Flowtary\WebRules`，保存后立即生效，回车即保存
  - `一键` 页：**关键字 → 批量启动 / 批量结束进程**，两个多行编辑器
    - `启动组（关键字 → 文件）`：目标是**文件全路径**，执行时逐个 `ShellExecute` 打开
      （工作目录取各自所在目录）
    - `关闭组（关键字 → 进程）`：目标是**进程名**（可带或不带 `.exe`），执行时按进程名
      结束进程（等价 `taskkill /F /IM`，用 Toolhelp 快照 + `TerminateProcess` 实现，**不弹控制台窗口**，
      且不会结束 Flowtary 自身）
    - 每行格式 `关键字 + 空格 + 目标;目标;…`（多个目标用英文分号分隔，路径含空格无妨），
      `#` 开头为注释，重复关键字取第一条
    - 例：启动组 `美化 D:\Tools\a.exe;D:\Tools\b.exe`；关闭组 `关闭多余软件 chrome;msedge`
    - 分别存 `HKCU\Software\Flowtary\GroupLaunch` 与 `GroupKill`（`REG_SZ`）
  - `主题` 页：
    - `主题样式`：11 套暗色主题（黑色简洁 / 透明Mac黑暗 / 透明蓝色 / 星空风格 / Obsidian /
      Honey-Amber / 极光青 / 森野绿 / 赛博紫 / 赤霞红 / 石墨灰），存 `HKCU\Software\Flowtary\Theme`
    - `透明度` / `圆角半径`：拖动即时预览，存 `ThemeTune`
    - 界面统一由 Slint 引擎按主题属性绘制，不再需要「界面美化 / 抗残影双缓冲」开关
  - `搜索权重` 页：**点击加权排序**的开关与性能参数（见下「点击加权排序」）
    - `启用点击权重记忆`：总开关，**默认勾选**（存 `HKCU\Software\Flowtary\WeightEnabled`）
    - `写入时机`：每次点击立即写入磁盘 / 延迟 3 秒合并写入磁盘（默认）/ 仅程序退出时写入磁盘
      （存 `WeightFlush`）。延迟合并模式下连续点击只触发一次写盘，退出时兜底落盘
    - `条目上限`：1000 / 5000（默认）/ 20000 / 50000 条（存 `WeightMaxEntries`）。
      内存与磁盘均按此裁剪，超限时优先淘汰权重最低的记录
    - `清空权重数据`：两步确认（3 秒内再点一次才执行）清空全部权重并写空数据文件
    - 页面显示当前已记忆条数；数据文件为 `%APPDATA%\Flowtary\weights.dat`
      （UTF-16 文本，每行 `搜索词 \x1f 文件完整路径 \x1f 权重`）
  - `排除路径` 页：**点开头文件夹开关** + 自定义排除路径列表
    - `不搜索 . 开头的文件与文件夹`：**默认勾选**。开启后，搜索文件/文件夹（`d`/`f`）时，
      路径中**任一层**名字以 `.` 开头即过滤——目录（`.git` / `.vscode` / `.cache` …）连同其内容跳过，
      以点开头的**文件**本身（`C:\proj\.gitignore`、`.env` 等）也一并过滤；搜文件夹时该目录自身也不出现。
      本地程序搜索只按「所在目录层」判断（程序名一般不以点开头）。
      存 `HKCU\Software\Flowtary\SkipDotFolders`（`1`=开 / `0`=关，缺省为开）
    - 排除路径列表：多行编辑器，每行一条（大小写不敏感，支持 `*` `?` 通配符），
      以排除项开头的文件/文件夹/程序会被过滤；`#` 开头为注释；「恢复默认」一键还原系统默认项
      （存 `HKCU\Software\Flowtary\ExcludePaths`）。保存后生效
    - 默认项含各盘符回收站、`System Volume Information`、`RECYCLER`、`node_modules`、
      `__pycache__` 及编辑器备份/临时文件（`*~`、`~$*`、`*.swp`）。
      **点开头文件夹由上方开关统一处理，不再写成硬编码默认项**
  - `索引目录` 页：旧版 `IndexDirs` 配置只读保留，不参与当前 d/f 搜索。历史配置可能包含 `C:\workshop`、`C:\software`；workshop `.exe` 专用 posting 已在 Flowtary 索引中实现，真实 C 卷快照未验收前不可用，详见 `docs/SEARCH_RESOURCE_ARCHITECTURE.md`。
  - `自学习` 页：**打开记忆**——用 `f`/`d` 前缀搜索（或直接普通搜索）并成功打开一个
    文件/文件夹/程序后，按「本次搜索词 → 完整路径」记为长期记忆，并在
    `%APPDATA%\Flowtary\learned` 镜像一个 `.lnk` 快捷方式；下次搜同一个词（或它的前缀）时，
    学习项无视 Flowtary / Windows Search / 程序目录是否命中，直接**置顶**出现在结果最前面
    （精确词组在前，**exe 优先**，再按打开次数与最近使用时间）。
    普通搜索记忆的范围同样受 `记录范围` 约束：默认只记 exe 与文件夹，所以
    不在开始菜单索引里的程序（如某些绿色 exe）也能靠一次打开被记住
    - `启用自学习`：总开关，**默认勾选**（存 `HKCU\Software\Flowtary\LearnEnabled`）
    - `记录范围`：仅 exe / **exe 与文件夹（默认）** / 所有文件与文件夹（存 `LearnScope`）。
      `d` 搜出的文件夹在默认档下也会记忆
    - `条目上限`：100 / 200 / 500（默认）/ 1000 / 2000 / 5000 条（存 `LearnMaxEntries`），
      超限时优先淘汰「打开次数最少、其次最久未用」的条目并连带删除其 `.lnk`
    - `过期清理`：**永不过期（默认，长期保留）** / 90 / 180 / 365 天未使用即清理
      （存 `LearnExpireDays`，启动时执行清理）
    - `打开快捷方式目录`：在资源管理器中打开 `%APPDATA%\Flowtary\learned`
    - `清空自学习数据`：两步确认（3 秒内再点一次才执行），删除全部记忆与 `.lnk`
    - 数据文件 `%APPDATA%\Flowtary\learned.dat`（UTF-16 文本，每行
      `搜索词 \x1f 完整路径 \x1f 次数 \x1f 最近使用时间 \x1f 快捷方式文件名`）；
      它是权威数据，`.lnk` 目录可人工查看/增删，**启动时双向同步一次**：
      被删掉的 `.lnk` 会遗忘对应条目；手动放进来的 `.lnk` 会以次数 1 被吸收为学习项
    - 写盘时机沿用 `搜索权重` 页的「写入时机」策略；命中排除路径/点开头过滤的条目不记录；
      `learned` 目录内的条目自身不会被学习
- **热键**：依次尝试 `Alt+Space` → `Alt+Q` → `Ctrl+Alt+Space`，全部被占用时弹窗提示；
  实际生效的组合显示在托盘提示文案中（本机 Alt+Space 常被 Flow.Launcher 等占用）。
  当输入框已聚焦时，这些本软件自带的全局 `Alt` 热键会被暂时屏蔽（交给「结果项快捷键」独占），不影响输入；
  其它非本软件的 `Alt+` 组合不受影响。
- **唤出宽限期**：唤出后的 900ms 内，窗口失焦（`WM_ACTIVATE(WA_INACTIVE)`）不再自动隐藏，
  只补抢一次前台。原因是抢前台期间系统会补一条失焦通知（前台被 UWP/任务管理器这类
  不让位的窗口占住时尤其明显），老逻辑会把刚唤出的面板立刻收掉，用户表现为
  「Alt+Space 要按两次才出来」。宽限期结束仍不在前台的面板会被收掉，避免留残面板。
- **热键连击**：刚唤出 1 秒内再次收到热键，不再按「切换」把窗口收掉（系统偶尔会把
  同一次按下派发两遍：低级钩子兜底 + `RegisterHotKey`）。
- **外观**：Win11 DWM 圆角 + 灰色描边（旧系统自动回退 GDI 1px 描边），可由设置 `主题` 页的
  `启用界面美化` 开关整体关闭；同页 `毛玻璃背景` 可叠加亚克力模糊。输入框加高至 56
  逻辑像素。
- **图标零资源**：托盘图标与窗口图标都用**系统自带字体现场绘制**——优先
  `Segoe MDL2 Assets` / `Segoe Fluent Icons` 的放大镜字形（`U+E721`，用 `GetGlyphIndices`
  探测码位是否存在），图标字体缺失时回退 `Segoe UI` 粗体字母「F」。**不引入任何 `.ico` 资源**。
  采用 **4× 超采样**：先在 4 倍尺寸上绘制整枚图标（黑圆底 + 白字形），再面积平均缩回目标尺寸，
  避免小尺寸直画导致纤细字形笔画糊成一团（高 DPI 下更明显）。**不写死像素点**：全部尺寸按统一比例缩放，比例 = max(系统 DPI 缩放,
  屏幕物理高度/1080)，高分辨率小屏上按比例放大不会显得过小；换屏唤醒时自动重算，
  字体随比例重建。
- **中文输入法**：组合串与候选窗锚定在光标处（`CFS_FORCE_POSITION` + `CFS_CANDIDATEPOS`，
  客户区坐标），不再跑到屏幕左上角。

- 网页指令：`{q}` 先做 **UTF-8 percent-encoding** 再替换进模板，`ShellExecute("open")`
  调起默认浏览器。
- 程序搜索范围（启动时一次性枚举，之后纯内存匹配）：
  1. 用户开始菜单 `%APPDATA%\Microsoft\Windows\Start Menu\Programs` 下全部 `.lnk`
  2. 系统开始菜单 `C:\ProgramData\Microsoft\Windows\Start Menu\Programs` 下全部 `.lnk`
  3. `C:\Program Files`、`C:\Program Files (x86)` 一级子目录下的 `.exe`
- 过滤：d/f 索引结果与上述程序搜索结果都受设置 `排除路径` 页影响——
  **默认跳过路径任一层以 `.` 开头的结果（含 `.gitignore` 这类点开头文件）**（该开关默认开），
  再叠加用户排除列表；网页指令与一键组不受影响。
- 查询内排除（`-关键词` 语法）：与上面的「排除路径」独立，是每次输入即时生效的临时过滤——
  以 `-` 开头的词命中即丢弃该行（程序搜索匹配名称/路径，`w` 匹配标题/进程/类名，
  `f`/`d` 由 Flowtary 索引或 Windows Search 过滤文件名与路径）；正向词与排除词分开解析，
  权重/自学习只以正向词作 key，故排除词不会污染记忆记录。
- 匹配排序：**点击权重（含自适应前缀推荐，见下）>** 精确 > 前缀 > 包含 > 子序列模糊，同级内开始菜单优先于 Program Files；
  最多显示 10 条。`.lnk` 通过 `IShellLink + IPersistFile` 解析目标路径，以其目录作为
  启动工作目录；图标懒加载缓存。
- **点击加权排序**：点击 / 回车 / `Alt+` 快捷键 / 右键「打开」执行某个本地文件、文件夹或程序条目后，
  针对本次输入框中的**有效搜索词**给该条目 +1 权重；相同有效词再次搜索时该条目排序提前，
  不同搜索词之间权重互相独立。规则：
  - 有效词 = 拆分前置命令关键字后的**实际搜索内容**，做标准化（去首尾空格 + 统一小写）作为记录 key；
    `f`/`d` 前缀只对后面的关键词记录（如 `f 报告` 记 `报告`），无前缀时整个输入即有效词
  - 命中不应保存的命令前缀（如 `gg`、`bd` 等网页指令）时，本次点击**完全不记录、不写入存储**
  - 条目以**文件完整绝对路径**为唯一标识，同名文件不混淆
  - Flowtary / Windows Search（`f`/`d`）结果返回后同样按权重稳定重排
  - **自适应前缀推荐**：搜索时额外聚合「已记录搜索词以当前输入为前缀」的历史权重
    （按真实点击次数累加），于是多点几次 `bilibili` → 哔哩哔哩后，只敲 `b` / `bi`
    也能把它顶到结果最前，输入随使用越来越短；单字符查询下有历史权重的条目
    不受「只保留精确/前缀」过滤限制（点过的不算噪音）。文件索引（`f`/`d`）重排
    同样适用；跟随「启用点击权重记忆」开关，无独立设置项，现有 `weights.dat`
    无需迁移、直接生效

## 构建与运行

```makefile
make build       # 完整构建：x64（主程序/hook）+ x86（hook/agent），产物汇到 build\
make release     # 版本自增 + 完整构建 + 输出到 dist\（可用 OUT= 覆盖输出目录）
make clean       # 清理 CMake 生成的产物
```
需要 VS 2022 / Build Tools 的 C++ 工作负载（x64 + x86）、CMake、GNU make、ninja（需在 PATH 中）；
底层由 CMake 生成 Ninja 构建文件。

```text
build\flowtary.exe   :: 主程序，启动后无主窗口、常驻托盘，可被全局热键唤出
build\evtest.exe     :: Everything IPC 协议冒烟测试工具（控制台）
```

### UI 自检（唤出链路）

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\uitest.ps1       # 唤出 / 连击 / 收起 四项断言
powershell -NoProfile -ExecutionPolicy Bypass -File tools\hotkey_repro.ps1 -StealFgMs 250
```

两个脚本都用 `PostMessage(WM_HOTKEY)` 触发唤出：合成按键带 `LLKHF_INJECTED` 标记，
低级键盘钩子按设计忽略注入事件，注入按键根本唤不出启动器，而 `WM_HOTKEY` 与真实热键
走同一条主进程 → 渲染器 → 抢前台链路。`hotkey_repro.ps1` 还能复现「唤出后前台被抢走」
这一现场（`-Block taskmgr` 用任务管理器占住前台，`-StealFgMs` 模拟外部抢焦点）。

> **热键占用提示**：若 `Alt + Space` 已被其他程序（如 Flow.Launcher）注册，启动时会弹窗
> 提示一次，并自动改用备用热键 `Alt + Q`。本机旧版进程的内存和 Everything IPC 数字仅是历史记录，
> 不代表目前 Flowtary 快照客户端或整机索引服务的资源表现。当前 d/f 的短时 IPC 数据见
> [C++ 快照查询接入记录](docs/INDEXER_CPP_INTEGRATION.md)。
> 注意：全屏独占游戏（如 VALORANT + Vanguard）前台时，热键可能被反作弊拦截或无法抢占
> 焦点，这是系统限制；切回正常桌面后即可正常使用。

运行前提：d/f 查询 Flowtary 已发布快照；当前尚无生产 C 卷快照生成器，所以自动模式在快照缺失时使用 Windows Search。

## d/f 搜索后端（当前实现）

d/f 已接入常驻只读快照查询进程，读取 `%LOCALAPPDATA%\Flowtary\index-C.fti`。自动模式有快照时优先 Flowtary；快照不存在时查询 Windows Search。也可在设置中强制选择 Flowtary 快照或 Windows Search。快照损坏、过期或查询超预算时显示失败，不改走目录遍历。真实 C 卷的完整快照生成尚未验收，因此当前默认仍落到 Windows Search。

注册表中旧 `IndexDirs` 配置仍可能包含 `C:\workshop` 与 `C:\software`，当前版本不消费这些配置。`C:\workshop` 下 `.exe` 的专用 posting 已由 Flowtary 索引实现；当前没有经过真实 C 卷验证的快照，因此该规则尚不能用于本机文件。全盘索引候选使用 MFT 初建与 USN 增量，仍需通过整机资源验收。方案与限制见 [搜索资源与索引架构方案](docs/SEARCH_RESOURCE_ARCHITECTURE.md)。

旧版 benchmark 与搜索架构记录不代表当前实现或安全验证结果。
## 独立历史诊断工具

`tools/evtest.cpp` 与 `build/evtest.exe` 仅用于独立协议诊断，不参与 Flowtary 搜索路由。

## 目录结构

```
src/main.cpp         全部实现（搜索后端调度 / 双后端结果合并 / 网页指令 / 程序枚举匹配 / 自绘 UI / 热键）
src/df_search.cpp/.h d/f 搜索后端：仅查询现有 Windows Search SystemIndex
tools/wsquery.cpp    d/f 后端诊断工具（只查询现有 Windows Search 索引）
tools/evtest.cpp     历史 Everything IPC 协议测试工具（不参与当前 d/f 路由）
vendor/ScreenCapture/  截图工具源码（git submodule，xland/ScreenCapture 2.4.25），构建产物 ScreenCapture.exe
vendor/Ling/           GUI 框架源码（git submodule，xland/Ling），OCR 链依赖
vendor/TinyOCR/        OCR 推理引擎源码（git submodule，xland/TinyOCR），基于 onnxruntime
vendor/ImageReader/    OCR 独立进程源码（git submodule，xland/ImageReader 1.0.2），构建产物 ImageReader.exe
vendor/CMakeLists.txt  第三方源码构建定义（不改动 submodule 内部，所有 target 在此声明）
cmake/msvc-include.cmake  MSVC include 路径自动检测（解决 ninja 生成器不传递 SDK 头文件路径的问题）
cmake/wrapper/Util.h   Ling::Util 头文件包装（替换 MSVC 不完全支持的 C++20 template lambda 宏）
CMakeLists.txt    CMake 构建定义（x64 主程序 + x86 hook/agent 双架构，MSVC /O2 /MT Release）
Makefile          Make 驱动入口（make build / make release / make clean）
```

### 截图工具（ScreenCapture）

`ScreenCapture.exe` 由 `vendor/ScreenCapture` 源码编译而来（C++20 + Direct2D/D3D11/DComposition），
与主程序同目录输出，Flowtary 通过 `ShellExecute` 以独立进程调用。

按 Flowtary 的实际需要，构建时**只保留截图 / 贴图 / OCR 三个模式**，
上游的录屏（MP4 + GIF）与长截图模块不参与编译：
`WinVideo.cpp` / `WinLong.cpp` / `ToolVideo.cpp` / `ToolLong.cpp` / `Win/cgif` 被排除，
`App.cpp` 与 `Tray.cpp` 会先生成剔除了这些模块引用的副本再编译——submodule 本身零改动，
裁剪规则集中在 `vendor/CMakeLists.txt`。

连带好处：录屏模块依赖的 ATL（`atlbase.h`）与 MediaFoundation 都不再需要，
本机未安装 ATL 组件也能正常构建。

### OCR 链（ImageReader）

`ImageReader.exe` 由 `vendor/ImageReader` 源码编译而来（C++20 + Ling + TinyOCR + onnxruntime），
与主程序同目录输出，Flowtary 通过 `ShellExecute` 以独立进程调用（`ss ocr` 命令）。

OCR 链的依赖关系：`ImageReader` → `TinyOCR` + `Ling` → `yoga` + `Clipper2`，
第三方依赖通过 vcpkg 的 `x64-windows-static` 三元组提供（opencv、onnxruntime）。

## 已知限制

- Flowtary 快照查询已接入 C++ d/f 界面；真实卷快照生成与持续 USN 增量仍未接入生产流程。
- `C:\workshop` 下 `.exe` 专用规则已在索引查询目录中实现，但需完整 C 卷快照才能用于真实文件；当前仍未完成真实卷验证。
- 全屏独占程序中热键仍可响应，但焦点抢占可能被系统限制
- 程序索引在启动时构建，安装/卸载新程序需重启 flowtary 生效
- UWP 应用不在搜索范围（按方案仅索引 .lnk 与一级 .exe）
- **商店应用目录需实机验收**：快速应用目录已查询开始菜单快捷方式、App Paths 和
  `shell:AppsFolder`，但打包应用启动与图标成本仍需在实际安装环境验证。
