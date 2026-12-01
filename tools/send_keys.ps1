param(
  [int[]]$Keys = @(0x12, 0x20)   # VK codes, pressed in order (all released in reverse)
)
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class K {
  [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
  [StructLayout(LayoutKind.Explicit, Size=40)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
  [DllImport("user32.dll", SetLastError=true)] public static extern uint SendInput(uint n, INPUT[] p, int size);
  public static void Down(ushort vk) {
    var inp = new INPUT { type = 1 };
    inp.ki.wVk = vk;
    SendInput(1, new INPUT[]{inp}, Marshal.SizeOf(typeof(INPUT)));
  }
  public static void Up(ushort vk) {
    var inp = new INPUT { type = 1 };
    inp.ki.wVk = vk; inp.ki.dwFlags = 0x0002;
    SendInput(1, new INPUT[]{inp}, Marshal.SizeOf(typeof(INPUT)));
  }
}
"@
foreach ($k in $Keys) { [K]::Down([uint16]$k); Start-Sleep -Milliseconds 40 }
$rev = @($Keys[($Keys.Count-1)..0])
foreach ($k in $rev) { [K]::Up([uint16]$k); Start-Sleep -Milliseconds 40 }
Write-Output ("sent {0}" -f ($Keys -join ','))
