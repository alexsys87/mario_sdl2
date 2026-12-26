# GUI test for dist\mario_sdl2.exe: runs the real window, drives it via SendInput, saves screenshots.
# Scenario 1 (1P): title -> Enter -> intro -> 1-1, run + jump, clean exit by Esc.
# Scenario 2 (2P): title -> Select (Backspace) -> 2 PLAYER GAME cursor -> Enter -> run into the first
#                 Goomba on purpose: after Mario loses a life the turn passes to Luigi (intro + HUD).
# Scenario 4: F1 controls help overlay (freezes the game, Esc closes help without quitting),
#             F9 dev menu (opens on F9; Esc closes the menu without quitting).
#requires -Version 5.1
param(
    [string]$Exe = (Join-Path $PSScriptRoot '..\dist\mario_sdl2.exe'),
    [string]$OutDir = (Join-Path $PSScriptRoot '..\build\gui')
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class GuiTest {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Sequential)] public struct MOUSEINPUT { public int dx, dy; public uint mouseData, dwFlags, time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Explicit)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; [FieldOffset(8)] public MOUSEINPUT mi; }
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr h);
    [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] a, int size);
    [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint mapType);
    public static void Key(ushort vk, bool down) {
        bool ext = (vk >= 0x21 && vk <= 0x28) || vk == 0x2D || vk == 0x2E || vk == 0x90 || vk == 0x6F || vk == 0xA3 || vk == 0xA5;
        INPUT[] a = new INPUT[1]; a[0].type = 1;
        a[0].ki.wVk = vk; a[0].ki.wScan = (ushort)MapVirtualKey(vk, 0);
        a[0].ki.dwFlags = (down ? 0u : 2u) | (ext ? 1u : 0u);
        SendInput(1, a, Marshal.SizeOf(typeof(INPUT)));
    }
    public static void Tap(ushort vk, int ms) { Key(vk, true); System.Threading.Thread.Sleep(ms); Key(vk, false); }
}
"@
[GuiTest]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path
function Focus-Win([IntPtr]$h) { [GuiTest]::BringWindowToTop($h) | Out-Null; [GuiTest]::SetForegroundWindow($h) | Out-Null; Start-Sleep -Milliseconds 120 }
function Save-Shot([IntPtr]$h, [string]$path) {
    $cr = New-Object GuiTest+RECT; [GuiTest]::GetClientRect($h, [ref]$cr) | Out-Null
    $pt = New-Object GuiTest+POINT; [GuiTest]::ClientToScreen($h, [ref]$pt) | Out-Null
    $w = $cr.R - $cr.L; $hh = $cr.B - $cr.T
    $bmp = New-Object System.Drawing.Bitmap $w, $hh
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($pt.X, $pt.Y, 0, 0, (New-Object System.Drawing.Size $w, $hh)); $g.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
    Write-Host "shot: $path (${w}x${hh})"
}
function Start-Game([string]$exePath) {
    $p = Start-Process -FilePath $exePath -PassThru
    $h = [IntPtr]::Zero
    for ($i = 0; $i -lt 80 -and $h -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 100; $p.Refresh(); $h = $p.MainWindowHandle }
    if ($h -eq [IntPtr]::Zero) { try { $p.Kill() } catch { }; throw 'window did not appear' }
    Start-Sleep -Milliseconds 900
    Focus-Win $h
    return @{ Proc = $p; Win = $h }
}
function Stop-Game($game, [string]$label) {
    $p = $game.Proc; $h = $game.Win
    Focus-Win $h
    [GuiTest]::Tap(0x1B, 60)           # Esc = quit
    if (-not $p.WaitForExit(3000)) {
        Write-Host ("diag " + $label + ": exited=" + $p.HasExited + " resp=" + $p.Responding + " cpu=" + $p.TotalProcessorTime + " title=" + $p.MainWindowTitle)
        try { Save-Shot $h (Join-Path $OutDir ('gui_fail_' + $label + '.png')) } catch { }
        try { $p.Kill() } catch { }
        throw "$label`: Esc did not quit"
    }
    if ($p.ExitCode -ne 0) { throw "$label`: exit code $($p.ExitCode)" }
    Write-Host "$label`: clean exit, code 0"
}

$exePath = (Resolve-Path $Exe).Path

# ---------------- Scenario 1: 1 PLAYER GAME ----------------
$game = Start-Game $exePath
$h = $game.Win
Save-Shot $h (Join-Path $OutDir 'gui_title.png')
[GuiTest]::Tap(0x0D, 60)           # Enter = Start
Start-Sleep -Milliseconds 450
Save-Shot $h (Join-Path $OutDir 'gui_intro.png')
Start-Sleep -Milliseconds 2200
Save-Shot $h (Join-Path $OutDir 'gui_play_start.png')
Focus-Win $h
[GuiTest]::Key(0x27, $true)        # hold Right
Start-Sleep -Milliseconds 650
[GuiTest]::Key(0x58, $true)        # hold X = jump while running
Start-Sleep -Milliseconds 220
Save-Shot $h (Join-Path $OutDir 'gui_play.png')
[GuiTest]::Key(0x58, $false)
Start-Sleep -Milliseconds 500
[GuiTest]::Key(0x27, $false)
Stop-Game $game '1P'

# ---------------- Scenario 2: 2 PLAYER GAME, turn passes to Luigi ----------------
$game = Start-Game $exePath
$h = $game.Win
Save-Shot $h (Join-Path $OutDir 'gui_title_1p.png')
[GuiTest]::Tap(0x08, 60)           # Backspace = Select: cursor moves to 2 PLAYER GAME
Start-Sleep -Milliseconds 250
Save-Shot $h (Join-Path $OutDir 'gui_title_2p.png')
Focus-Win $h
[GuiTest]::Tap(0x0D, 60)           # Enter = Start (2 players)
Start-Sleep -Milliseconds 2500     # intro is over, 1-1 started
Focus-Win $h
[GuiTest]::Key(0x27, $true)        # run right into the first Goomba
Start-Sleep -Milliseconds 4300
[GuiTest]::Key(0x27, $false)
Save-Shot $h (Join-Path $OutDir 'gui_2p_death.png')
Start-Sleep -Milliseconds 2400     # 130f death + start of Luigi's 90f intro
Save-Shot $h (Join-Path $OutDir 'gui_2p_luigi_intro.png')
Start-Sleep -Milliseconds 1900     # Luigi playing 1-1
Save-Shot $h (Join-Path $OutDir 'gui_2p_luigi_play.png')
Stop-Game $game '2P'

# ---------------- Scenario 3: pause (Enter in 1-1 freezes the game, Enter again resumes) ----------------
$game = Start-Game $exePath
$h = $game.Win
[GuiTest]::Tap(0x0D, 60)           # Enter = Start
Start-Sleep -Milliseconds 2500     # intro is over, 1-1 started
Focus-Win $h
[GuiTest]::Key(0x27, $true)        # hold Right: Mario walks right
Start-Sleep -Milliseconds 900
[GuiTest]::Tap(0x0D, 60)           # Enter = Start: pause while Right stays held
Start-Sleep -Milliseconds 250
$pa = Join-Path $OutDir 'gui_pause_a.png'
Save-Shot $h $pa
Start-Sleep -Milliseconds 800      # ~48 frames: an unpaused Mario would have moved ~70 px
$pb = Join-Path $OutDir 'gui_pause_b.png'
Save-Shot $h $pb
$ha = (Get-FileHash $pa -Algorithm SHA256).Hash
$hb = (Get-FileHash $pb -Algorithm SHA256).Hash
if ($ha -ne $hb) { throw 'pause: the screen kept changing while paused' }
Write-Host 'pause: screen frozen while paused (two shots 0.8 s apart are byte-identical)'
[GuiTest]::Tap(0x0D, 60)           # Enter = Start: resume (Right is still held)
Start-Sleep -Milliseconds 700
$pc = Join-Path $OutDir 'gui_pause_c.png'
Save-Shot $h $pc
[GuiTest]::Key(0x27, $false)
$hc = (Get-FileHash $pc -Algorithm SHA256).Hash
if ($hc -eq $hb) { throw 'pause: the game did not resume after the second Enter' }
Write-Host 'pause: game resumed after the second Enter (Mario moved again)'
Stop-Game $game 'pause'

# ---------------- Scenario 4: F1 controls help + F9 dev menu ----------------
$game = Start-Game $exePath
$h = $game.Win
[GuiTest]::Tap(0x0D, 60)           # Enter = Start
Start-Sleep -Milliseconds 2500     # intro is over, 1-1 started
Focus-Win $h
[GuiTest]::Key(0x27, $true)        # hold Right
Start-Sleep -Milliseconds 600
$hpre = Join-Path $OutDir 'gui_help_before.png'
Save-Shot $h $hpre
[GuiTest]::Tap(0x70, 60)           # F1 = controls help
Start-Sleep -Milliseconds 300
$h1 = Join-Path $OutDir 'gui_help_a.png'
Save-Shot $h $h1
Start-Sleep -Milliseconds 800
$h2 = Join-Path $OutDir 'gui_help_b.png'
Save-Shot $h $h2
$hashPre = (Get-FileHash $hpre -Algorithm SHA256).Hash
$hash1 = (Get-FileHash $h1 -Algorithm SHA256).Hash
$hash2 = (Get-FileHash $h2 -Algorithm SHA256).Hash
if ($hashPre -eq $hash1) { throw 'help: F1 overlay is not visible' }
if ($hash1 -ne $hash2) { throw 'help: screen kept changing while the help overlay was open' }
Write-Host 'help: F1 overlay visible and game frozen while open'
Focus-Win $h
[GuiTest]::Tap(0x1B, 60)           # Esc closes help (must not quit the game)
Start-Sleep -Milliseconds 350
if ($game.Proc.HasExited) { throw 'help: Esc quit the game instead of closing help' }
$h3 = Join-Path $OutDir 'gui_help_closed.png'
Save-Shot $h $h3
Start-Sleep -Milliseconds 450      # Right still held: Mario moves again
$h4 = Join-Path $OutDir 'gui_help_resumed.png'
Save-Shot $h $h4
[GuiTest]::Key(0x27, $false)
$hash3 = (Get-FileHash $h3 -Algorithm SHA256).Hash
$hash4 = (Get-FileHash $h4 -Algorithm SHA256).Hash
if ($hash3 -eq $hash4) { throw 'help: game did not resume after Esc closed the help' }
Write-Host 'help: Esc closed the overlay (game still running) and the game resumed'
Focus-Win $h
[GuiTest]::Tap(0x78, 60)           # F9 = dev menu
Start-Sleep -Milliseconds 300
$dm1 = Join-Path $OutDir 'gui_devmenu.png'
Save-Shot $h $dm1
$hashDm = (Get-FileHash $dm1 -Algorithm SHA256).Hash
if ($hashDm -eq $hash4) { throw 'dev menu: F9 did not open the menu' }
Start-Sleep -Milliseconds 500
$dm2 = Join-Path $OutDir 'gui_devmenu_b.png'
Save-Shot $h $dm2
if ((Get-FileHash $dm2 -Algorithm SHA256).Hash -ne $hashDm) { throw 'dev menu: screen changed while the menu was open' }
Write-Host 'dev menu: F9 opened the menu and the game froze'
Focus-Win $h
[GuiTest]::Tap(0x1B, 60)           # Esc closes the menu (must not quit the game)
Start-Sleep -Milliseconds 300
if ($game.Proc.HasExited) { throw 'dev menu: Esc quit the game instead of closing the menu' }
Stop-Game $game 'helpdev'

Write-Host "GUI TEST OK"
