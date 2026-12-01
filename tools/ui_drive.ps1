param(
  [string]$Title = "flowtary-slint",
  [switch]$Show,
  [string]$Text = "",
  [switch]$Enter,
  [switch]$ClearFirst,
  [switch]$NoClick,
  [int]$ClickX = -1,
  [int]$ClickY = -1,
  [string]$Send = ""
)
Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public class U {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] p, int size);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] public struct MOUSEINPUT { public int dx; public int dy; public uint mouseData; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
  [StructLayout(LayoutKind.Explicit, Size=40)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public MOUSEINPUT mi; }
  public static IntPtr FindBig(string want) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, l) => {
      var t = new StringBuilder(256); GetWindowTextW(h, t, 256);
      var c = new StringBuilder(256); GetClassNameW(h, c, 256);
      if (t.ToString() == want && c.ToString() == "Window Class") {
        RECT r; GetWindowRect(h, out r);
        int w = r.Right - r.Left, ht = r.Bottom - r.Top;
        if (w > 300 && ht > 80) { found = h; return false; }
      }
      return true;
    }, IntPtr.Zero);
    return found;
  }
  public static void Click(int x, int y) {
    int sx = GetSystemMetrics(0), sy = GetSystemMetrics(1);
    var mv = new INPUT { type = 0 };
    mv.mi.dx = (int)((x * 65535L) / (sx > 1 ? sx - 1 : 1));
    mv.mi.dy = (int)((y * 65535L) / (sy > 1 ? sy - 1 : 1));
    mv.mi.dwFlags = 0x8000 | 0x0001 | 0x0002;  // ABSOLUTE | MOVE | VIRTUALDESKTOP
    var dn = new INPUT { type = 0 }; dn.mi.dwFlags = 0x0002 | 0x8000 | 0x0001;
    var up = new INPUT { type = 0 }; up.mi.dwFlags = 0x0004 | 0x8000 | 0x0001;
    SendInput(1, new INPUT[]{mv}, Marshal.SizeOf(typeof(INPUT)));
    System.Threading.Thread.Sleep(30);
    SendInput(1, new INPUT[]{dn}, Marshal.SizeOf(typeof(INPUT)));
    System.Threading.Thread.Sleep(30);
    SendInput(1, new INPUT[]{up}, Marshal.SizeOf(typeof(INPUT)));
  }
}
"@
$h = [U]::FindBig($Title)
if ($h -eq [IntPtr]::Zero) { Write-Output "NOTFOUND"; exit 2 }
# test harness: force an on-screen position first (launcher may sit off-screen after display changes)
[U]::SetWindowPos($h, [IntPtr]::Zero, 300, 200, 0, 0, 0x0001 -bor 0x0040) | Out-Null  # SWP_NOSIZE|SWP_SHOWWINDOW
Start-Sleep -Milliseconds 200
[U]::ShowWindow($h, 5) | Out-Null
Start-Sleep -Milliseconds 200
if (-not $NoClick) {
  $r = New-Object U+RECT
  [U]::GetWindowRect($h, [ref]$r) | Out-Null
  $cx = [int](($r.Left + $r.Right) / 2)
  $cy = [int](($r.Top + $r.Bottom) / 2)
  [U]::Click($cx, $cy)
  Start-Sleep -Milliseconds 400
}
[U]::SetForegroundWindow($h) | Out-Null
Start-Sleep -Milliseconds 200
$fg = [U]::GetForegroundWindow()
Write-Output ("HWND={0} fg={1} same={2}" -f $h, $fg, ($fg -eq $h))
if ($ClearFirst) {
  Add-Type -AssemblyName System.Windows.Forms
  # Ctrl+A does not reliably reach the input box; backspace spam is deterministic.
  [System.Windows.Forms.SendKeys]::SendWait(("{BS}" * 60))
  Start-Sleep -Milliseconds 250
}
if ($Text -ne "") {
  Add-Type -AssemblyName System.Windows.Forms
  foreach ($ch in $Text.ToCharArray()) { [System.Windows.Forms.SendKeys]::SendWait("$ch"); Start-Sleep -Milliseconds 25 }
  Start-Sleep -Milliseconds 700
  Write-Output ("TYPED {0}" -f $Text)
}
if ($Send -ne "") {
  Add-Type -AssemblyName System.Windows.Forms
  [System.Windows.Forms.SendKeys]::SendWait($Send)
  Start-Sleep -Milliseconds 900
  Write-Output ("SENT {0}" -f $Send)
}
if ($ClickX -ge 0 -and $ClickY -ge 0) {
  $r2 = New-Object U+RECT
  [U]::GetWindowRect($h, [ref]$r2) | Out-Null
  [U]::Click([int]($r2.Left + $ClickX), [int]($r2.Top + $ClickY))
  Start-Sleep -Milliseconds 900
  Write-Output ("CLICKED client {0},{1}" -f $ClickX, $ClickY)
}
if ($Enter) {
  Add-Type -AssemblyName System.Windows.Forms
  [System.Windows.Forms.SendKeys]::SendWait("{ENTER}")
  Start-Sleep -Milliseconds 900
  Write-Output "ENTER"
}
