# 复现「Alt+Space 要按两次才唤出」：走真实的唤出链路（WM_HOTKEY），
# 每 10ms 采样启动器窗口可见性，看它是不是刚显示就被自己收掉。
#
# 为什么用 PostMessage(WM_HOTKEY) 而不是合成按键：
#   合成按键会被低级键盘钩子按设计忽略（LLKHF_INJECTED），系统也不给
#   注入事件派发 RegisterHotKey；而 WM_HOTKEY 与真实热键走的是同一条
#   主进程 → 渲染器 show_ui → 抢前台的链路，足以复现「显示后被自己收掉」。
#
# 用法：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\hotkey_repro.ps1
#     -StealFgMs 250          唤出 250ms 后把前台抢给别的窗口（模拟外部抢焦点）
#     -Block taskmgr|calc     先让任务管理器/UWP 应用占住前台（抢前台会被系统拒绝）
#     -SimulateDeactivateMs N 唤出 N 毫秒后投递 WM_ACTIVATE(WA_INACTIVE)
#     -HoldKeys               同时按住 Alt+Space 不放（模拟真实按下时还没松手）

param(
    [int]$WatchMs = 1500,
    [switch]$HoldKeys,             # 同时按住 Alt+Space（模拟真实按下时还没松手）
    [ValidateSet('Post','Inject')] [string]$Mode = 'Post',
    [ValidateSet('none','taskmgr','calc')] [string]$Block = 'none',  # 先让谁占住前台
    [int]$SimulateDeactivateMs = 0,  # >0：唤出后 N 毫秒向渲染器窗口投递 WM_ACTIVATE(WA_INACTIVE)
    [int]$StealFgMs = 0               # >0：唤出后 N 毫秒把前台抢给别的窗口（模拟外部抢焦点）
)

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public class R {
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr h);
    [DllImport("user32.dll")] public static extern bool AttachThreadInput(uint a, uint b, bool c);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
}
'@

# 抢前台：AttachThreadInput 借用前台线程的权限，再 SetForegroundWindow
function Set-Foreground([IntPtr]$h) {
    if ($h -eq [IntPtr]::Zero) { return $false }
    $fg = [R]::GetForegroundWindow()
    $fgPid = 0
    $fgTid = [R]::GetWindowThreadProcessId($fg, [ref]$fgPid)
    $myTid = [R]::GetCurrentThreadId()
    $attached = $false
    if ($fgTid -and $fgTid -ne $myTid) { $attached = [R]::AttachThreadInput($myTid, $fgTid, $true) }
    [void][R]::BringWindowToTop($h)
    [void][R]::SetForegroundWindow($h)
    if ($attached) { [void][R]::AttachThreadInput($myTid, $fgTid, $false) }
    return ([R]::GetForegroundWindow() -eq $h)
}

$main = Get-Process | Where-Object { $_.ProcessName -like 'flowtary*' -and $_.ProcessName -notlike '*slint*' } | Select-Object -First 1
if (-not $main) { Write-Output "RESULT: FAIL no flowtary process"; exit 1 }

# 主进程消息窗口（类名 FlowtaryLauncher；界面本身在渲染器进程里）
$mainHwnd = [R]::FindWindowW("FlowtaryLauncher", [NullString]::Value)
if ($mainHwnd -eq [IntPtr]::Zero) { Write-Output "RESULT: FAIL main-window-not-found"; exit 1 }
Write-Output ("main pid=" + $main.Id + " hwnd=" + $mainHwnd)

# 渲染器界面窗口（标题固定 flowtary-slint）；首次唤起时渲染器才启动，需要等它起来
$ui = [R]::FindWindowW([NullString]::Value, "flowtary-slint")
if ($ui -eq [IntPtr]::Zero) {
    [void][R]::PostMessage($mainHwnd, 0x0312, [IntPtr]1, [IntPtr]0)   # 先唤一次把渲染器拉起来
    for ($i = 0; $i -lt 40; $i++) {
        Start-Sleep -Milliseconds 100
        $ui = [R]::FindWindowW([NullString]::Value, "flowtary-slint")
        if ($ui -ne [IntPtr]::Zero) { break }
    }
}
if ($ui -eq [IntPtr]::Zero) { Write-Output "RESULT: FAIL renderer-ui-not-found"; exit 1 }

$WM_HOTKEY = 0x0312
$KEYUP = 2

# 归位：直接给渲染器窗口发 WM_CLOSE（确定性强，不依赖前台焦点与热键切换语义）
if ([R]::IsWindowVisible($ui)) {
    [void][R]::PostMessage($ui, 0x0010, [IntPtr]0, [IntPtr]0)   # WM_CLOSE
    Start-Sleep -Milliseconds 700
}
if ([R]::IsWindowVisible($ui)) { Write-Output "WARN: launcher still visible before test" }
Write-Output ("before: visible=" + [R]::IsWindowVisible($ui))

# 让别的窗口占住前台：这类窗口（UWP/任务管理器）会拒绝让出前台，
# 正是「SetForegroundWindow 被拒 → 抢前台走完整流程 → 把自己收了」的触发条件
if ($Block -ne 'none') {
    if ($Block -eq 'taskmgr') { Start-Process taskmgr -ErrorAction SilentlyContinue }
    else { Start-Process calc -ErrorAction SilentlyContinue }
    Start-Sleep -Milliseconds 1500
    Write-Output ("blocker foreground, fg=" + [R]::GetForegroundWindow())
}

if ($HoldKeys) {
    [R]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero)   # Alt down
    [R]::keybd_event(0x20, 0, 0, [UIntPtr]::Zero)   # Space down
}

switch ($Mode) {
    'Inject' { }   # 只发注入按键，走系统 RegisterHotKey 派发
    default { [void][R]::PostMessage($mainHwnd, $WM_HOTKEY, [IntPtr]1, [IntPtr]0) }
}

$sw = [Diagnostics.Stopwatch]::StartNew()
$events = @()
$last = [R]::IsWindowVisible($ui)
$deactivated = $false
$stolen = $false
$stoleWindow = [IntPtr]::Zero
while ($sw.ElapsedMilliseconds -lt $WatchMs) {
    if ($SimulateDeactivateMs -gt 0 -and -not $deactivated -and
        $sw.ElapsedMilliseconds -ge $SimulateDeactivateMs) {
        # 直接投递 WM_ACTIVATE(WA_INACTIVE)：模拟「刚唤出就被别的东西抢走前台」
        [void][R]::PostMessage($ui, 0x0026, [IntPtr]0, [IntPtr]0)
        $deactivated = $true
    }
    if ($StealFgMs -gt 0 -and -not $stolen -and $sw.ElapsedMilliseconds -ge $StealFgMs) {
        # 外部抢前台：先确保面板在前台（否则它的失焦通知不会触发隐藏逻辑），
        # 再把前台抢给别的窗口 —— 这正是线上「面板刚出现就被自己收掉」的现场。
        if (-not (Set-Foreground $ui)) { Write-Output "warn: cannot focus launcher" }
        Start-Sleep -Milliseconds 120
        $stoleWindow = [R]::FindWindowW("CabinetWClass", [NullString]::Value)   # 资源管理器窗口
        if ($stoleWindow -eq [IntPtr]::Zero) { $stoleWindow = [R]::GetForegroundWindow() }
        [void](Set-Foreground $stoleWindow)
        Write-Output ("stole foreground at " + $sw.ElapsedMilliseconds + "ms -> " + $stoleWindow)
        $stolen = $true
    }
    $v = [R]::IsWindowVisible($ui)
    if ($v -ne $last) {
        $events += ("{0,5}ms visible={1}" -f $sw.ElapsedMilliseconds, $v)
        $last = $v
    }
    Start-Sleep -Milliseconds 10
}

if ($HoldKeys) {
    [R]::keybd_event(0x20, 0, $KEYUP, [UIntPtr]::Zero)
    [R]::keybd_event(0x12, 0, $KEYUP, [UIntPtr]::Zero)
}

$events | ForEach-Object { Write-Output $_ }
if ($events.Count -eq 0) { Write-Output "(no visibility change)" }

$up = $events | Where-Object { $_ -match 'visible=True' } | Select-Object -First 1
$down = $events | Where-Object { $_ -match 'visible=False' } | Select-Object -First 1
if ($up -and $down) {
    Write-Output "RESULT: BUG-REPRO shown then auto-hidden (user must press hotkey again)"
} elseif ($up) {
    Write-Output "RESULT: OK window stayed up"
} else {
    Write-Output "RESULT: FAIL window never appeared"
}
