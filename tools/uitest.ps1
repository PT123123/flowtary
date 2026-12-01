# Flowtary 启动器 UI 自检（唤出 / 连击 / 收起）
#
# 为什么用 PostMessage(WM_HOTKEY) 而不是合成按键：
#   合成按键（keybd_event/SendInput）带 LLKHF_INJECTED 标记，低级键盘钩子按设计
#   忽略注入事件，系统也不保证给注入事件派发 RegisterHotKey，所以注��按键根本唤不出
#   启动器。WM_HOTKEY 与真实热键走的是同一条主进程 → 渲染器 → 抢前台链路。
#
# 用法：powershell -NoProfile -ExecutionPolicy Bypass -File tools\uitest.ps1

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public class U {
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
}
'@

$WM_HOTKEY = 0x0312
$WM_CLOSE  = 0x0010

$mainHwnd = [U]::FindWindowW("FlowtaryLauncher", [NullString]::Value)
if ($mainHwnd -eq [IntPtr]::Zero) { Write-Output "RESULT: FAIL main-window-not-found (Flowtary 在跑吗)"; exit 1 }

$ui = [U]::FindWindowW([NullString]::Value, "flowtary-slint")
if ($ui -eq [IntPtr]::Zero) {
    [void][U]::PostMessage($mainHwnd, $WM_HOTKEY, [IntPtr]1, [IntPtr]0)   # 首次唤起才会拉起渲染器
    for ($i = 0; $i -lt 40; $i++) {
        Start-Sleep -Milliseconds 100
        $ui = [U]::FindWindowW([NullString]::Value, "flowtary-slint")
        if ($ui -ne [IntPtr]::Zero) { break }
    }
}
if ($ui -eq [IntPtr]::Zero) { Write-Output "RESULT: FAIL renderer-ui-not-found"; exit 1 }

$fail = @()
function Reset-Panel {
    if ([U]::IsWindowVisible($ui)) {
        [void][U]::PostMessage($ui, $WM_CLOSE, [IntPtr]0, [IntPtr]0)
        Start-Sleep -Milliseconds 600
    }
}
function Wake { [void][U]::PostMessage($mainHwnd, $WM_HOTKEY, [IntPtr]1, [IntPtr]0); Start-Sleep -Milliseconds 700 }
function Check($name, $ok) {
    if ($ok) { Write-Output ("PASS  " + $name) } else { Write-Output ("FAIL  " + $name); $script:fail += $name }
}

# 1) 唤出
Reset-Panel
Wake
Check "唤出后面板可见" ([U]::IsWindowVisible($ui))

# 2) 连按两次热键：同一次按下可能被系统派发两遍（钩子兜底 + RegisterHotKey），
#    面板不能因此自己消失（这是「要按两次才唤出」的老毛病）
[void][U]::PostMessage($mainHwnd, $WM_HOTKEY, [IntPtr]1, [IntPtr]0)
Start-Sleep -Milliseconds 60
[void][U]::PostMessage($mainHwnd, $WM_HOTKEY, [IntPtr]1, [IntPtr]0)
Start-Sleep -Milliseconds 900
Check "连按两次热键后面板仍在" ([U]::IsWindowVisible($ui))

# 3) 收起（WM_CLOSE 与 ESC 等价路径）
[void][U]::PostMessage($ui, $WM_CLOSE, [IntPtr]0, [IntPtr]0)
Start-Sleep -Milliseconds 600
Check "关闭后面板已隐藏" (-not [U]::IsWindowVisible($ui))

# 4) 再唤出
Wake
Check "可以再次唤出" ([U]::IsWindowVisible($ui))
Reset-Panel

if ($fail.Count -eq 0) { Write-Output "RESULT: PASS all checks"; exit 0 }
Write-Output ("RESULT: FAIL " + ($fail -join ', ')); exit 1
