# Boots the desktop ISO in a GUI QEMU window over TAP + Windows ICS.
# The desync engine only reaches the censor if QEMU forwards the guest's real
# TCP segments: slirp (-netdev user) reassembles them and erases the split.
# ICS is an IP NAT: it leaves the segments alone and keeps Wi-Fi associated.
# The kernel ships with slirp's 10.0.2.15/10.0.2.2 defaults, so on a TAP link
# we must type `dhcp` into the guest once it boots (same as probe_win.ps1).
param(
    [string]$Qemu = "C:\Program Files\qemu\qemu-system-x86_64.exe",
    [string]$Iso = "",
    [string]$WifiName = "Wi-Fi",
    [string]$TapName = "outline-tap0",
    [string]$Mem = "8120"
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    (New-Object Security.Principal.WindowsPrincipal($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}
if (-not (Test-Admin)) {
    $a = @("-NoProfile", "-WindowStyle", "Hidden", "-ExecutionPolicy", "Bypass",
           "-File", "`"$PSCommandPath`"",
           "-Qemu", "`"$Qemu`"", "-WifiName", "`"$WifiName`"",
           "-TapName", "`"$TapName`"", "-Mem", "$Mem")
    if ($Iso) { $a += @("-Iso", "`"$Iso`"") }
    # OKVM_QEMU_EXTRA is inherited by the elevated process.
    # Hidden at both levels: no console window flashes beside the QEMU window.
    $p = Start-Process -FilePath "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" `
                       -ArgumentList $a -Verb RunAs -WindowStyle Hidden -PassThru -Wait
    exit $p.ExitCode
}

$here = Split-Path -Parent $PSCommandPath
$root = Split-Path -Parent (Split-Path -Parent $here)
if (-not $Iso) { $Iso = Join-Path $root "kanarchy-desktop.iso" }
if (-not (Test-Path $Qemu)) { throw "qemu not found: $Qemu" }
if (-not (Test-Path $Iso)) { throw "iso not found: $Iso" }

$logdir = Join-Path $root "logs"
New-Item -ItemType Directory -Force $logdir | Out-Null
$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$trace = Join-Path $logdir "gui_ics_$stamp.log"
$serial = Join-Path $logdir "gui_ics_${stamp}_serial.log"
Start-Transcript -Path $trace -Force | Out-Null
Write-Host "GUI ICS log: $trace"
Write-Host "guest serial: $serial"

function Read-Log {
    if (-not (Test-Path $serial)) { return "" }
    $fs = [System.IO.File]::Open($serial, "Open", "Read", "ReadWrite")
    try { (New-Object System.IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Close() }
}
function Wait-Log([string]$pat, [int]$sec) {
    $t = [DateTime]::Now
    while (([DateTime]::Now - $t).TotalSeconds -lt $sec) {
        if ((Read-Log) -match $pat) { return $true }
        Start-Sleep -Milliseconds 250
    }
    return $false
}
function Hmp([string[]]$cmds) {
    try {
        $c = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $script:port)
        $w = New-Object System.IO.StreamWriter($c.GetStream())
        foreach ($m in $cmds) { $w.Write("$m`n"); $w.Flush(); Start-Sleep -Milliseconds 25 }
        Start-Sleep -Milliseconds 200; $c.Close()
    } catch { }
}
function Send-Keys([string]$s) {
    $map = @{ ' ' = 'spc'; '/' = 'slash'; '.' = 'dot'; ':' = 'shift-semicolon'; '-' = 'minus';
              "`n" = 'ret'; '=' = 'equal'; '_' = 'shift-minus' }
    $c = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $script:port)
    $w = New-Object System.IO.StreamWriter($c.GetStream())
    foreach ($ch in $s.ToCharArray()) {
        $k = if ($map.ContainsKey([string]$ch)) { $map[[string]$ch] }
             elseif ([char]::IsUpper($ch)) { "shift-" + [string]([char]::ToLower($ch)) }
             else { [string]$ch }
        $w.Write("sendkey $k`n"); $w.Flush(); Start-Sleep -Milliseconds 40
    }
    Start-Sleep -Milliseconds 120
    $c.Close()
}

# run-windows.bat passes extra QEMU arguments through this variable so no
# quoting layer can split them (same trick as probe_tap.ps1's profile list).
$extra = @()
if ($env:OKVM_QEMU_EXTRA) {
    $extra = @([regex]::Matches($env:OKVM_QEMU_EXTRA, '"[^"]*"|\S+') |
               ForEach-Object { $_.Value.Trim('"') })
}

$setup = Join-Path $here "ics_setup.ps1"
$statePath = Join-Path $logdir "ics_state.json"
$setupDone = $false
$vm = $null
$rc = 0
try {
    if (Test-Path $statePath) {
        if (@(Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue).Count) {
            throw "stale ICS state while QEMU is running - another probe owns it"
        }
        Write-Host "clearing stale ICS state from a previous run"
        & $setup -Action Restore
    }

    Write-Host "--- host preflight ---"
    Get-NetRoute -DestinationPrefix '0.0.0.0/0' | Select-Object InterfaceIndex,NextHop,RouteMetric `
        | Format-Table -AutoSize | Out-Host
    try {
        (Resolve-DnsName example.com -ErrorAction Stop | Where-Object { $_.IPAddress } | Select-Object -First 1).IPAddress `
            | ForEach-Object { "host dns example.com -> $_" }
    } catch { "host dns example.com FAILED: $($_.Exception.Message)" }

    & $setup -Action Setup -PublicName $WifiName -PrivateName $TapName
    $setupDone = $true
    $st = Get-Content -Raw $statePath | ConvertFrom-Json
    if (-not $st.private_ip) { throw "$TapName has no ICS address - guest DHCP would fail" }

    $l = [System.Net.Sockets.TcpListener]::New([System.Net.IPAddress]::Loopback, 0)
    $l.Start()
    $script:port = $l.LocalEndpoint.Port
    $l.Stop()

    Start-Process -FilePath "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" `
                  -ArgumentList @("-NoProfile", "-WindowStyle", "Hidden", "-ExecutionPolicy", "Bypass",
                                  "-File", "`"$root\tools\maximize-qemu.ps1`"") | Out-Null

    $qargs = @(
        "-accel", "whpx", "-accel", "tcg", "-smp", "4", "-m", "$Mem",
        "-cdrom", $Iso, "-boot", "d", "-vga", "virtio",
        "-display", "gtk,zoom-to-fit=on,keep-aspect-ratio=on",
        "-device", "qemu-xhci", "-device", "usb-tablet",
        "-device", "e1000,netdev=net0",
        "-netdev", "tap,id=net0,ifname=$TapName,script=no,downscript=no",
        "-serial", "file:$serial",
        "-monitor", "tcp:127.0.0.1:$($script:port),server,nowait",
        "-audiodev", "sdl,id=snd0,out.buffer-length=120000,in.voices=0,out.frequency=48000",
        "-device", "AC97,audiodev=snd0"
    ) + $extra

    Write-Host "booting over TAP+ICS: $TapName -> $($st.private_ip) (VPN must be off)"
    $vm = Start-Process -FilePath $Qemu -ArgumentList $qargs -PassThru
    if (-not (Wait-Log '\[mem\] heap' 60)) { throw "guest did not boot (see $serial)" }
    Start-Sleep -Seconds 4
    Write-Host "guest booted - asking for DHCP on the TAP link"
    Send-Keys "dhcp`n"
    if (-not (Wait-Log '\[w\] dhcp: address' 20)) {
        throw "guest got no DHCP lease on TAP - check ICS (see $serial)"
    }
    ((Read-Log) -split "`n" | Where-Object { $_ -match '\[w\] dhcp: address' } | Select-Object -Last 1).Trim() `
        | ForEach-Object { "guest dhcp: $_" }
    Wait-Process -Id $vm.Id
    $rc = 0
} catch {
    Write-Host "GUI ICS run failed: $($_.Exception.Message)"
    Write-Host $_.InvocationInfo.PositionMessage
    $rc = 1
} finally {
    if ($vm -and -not $vm.HasExited) {
        Hmp @("quit")
        Start-Sleep -Milliseconds 800
        if (-not $vm.HasExited) { Stop-Process -Id $vm.Id -Force -ErrorAction SilentlyContinue }
    }
    if ($setupDone) {
        try { & $setup -Action Restore }
        catch { Write-Host "ICS RESTORE FAILED - run: ics_setup.ps1 -Action Restore  ($_.Exception.Message)" }
    }
    if (Test-Path $serial) {
        Write-Host "=== guest serial: dhcp / dns / tls / errors ==="
        Get-Content $serial | Select-String -Pattern 'dhcp:|dns|tls-net|blackwall|error|fail' `
            | Select-Object -Last 40 | ForEach-Object { $_.Line }
        Write-Host "=== guest serial tail ==="
        Get-Content $serial -Tail 40
    }
    Write-Host "=== done (exit $rc) ==="
    Stop-Transcript | Out-Null
}
exit $rc
