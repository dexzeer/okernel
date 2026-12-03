# One-shot L2/L3 probe: set up either a network bridge or ICS on the TAP
# adapter, run the desync sweep with real guest frames, then always restore.
# Self-elevates because opening the TAP and changing sharing need admin.
param(
    [int]$UrlTimeout = 75,
    [int]$WaitSecs = 900,
    [switch]$NoWait,
    [string]$Profiles = "",
    [string]$WifiName = "Wi-Fi",
    [switch]$AllowWifi,
    [switch]$UseIcs,
    [switch]$NoStopOnPass,
    [switch]$Confirm,                  # 3x ttl=5 interleaved with ttl=64 controls
    [switch]$Quick,                    # override the .bat's default -Confirm
    [string]$Tag = ""
)
$ErrorActionPreference = "Stop"
if (-not $Profiles -and $env:OKVM_PROFILES) { $Profiles = $env:OKVM_PROFILES }
if ($Quick) { $Confirm = $false }
if ($Confirm) {
    # 'tspu' now resets to the boot default, which already has ttl=5.
    # Spell out ttl=64 so this is a real A/B control.
    $Profiles = "tspu ttl=5|tspu ttl=64|tspu ttl=5|tspu ttl=64|tspu ttl=5|tspu ttl=64"
    $NoStopOnPass = $true
}
if (-not $Profiles) {
    $Profiles = "tspu|tspu ttl=5|tspu fooling=badseq|tspu repeats=2"
}

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    (New-Object Security.Principal.WindowsPrincipal($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}
if (-not (Test-Admin)) {
    # Start-Process joins -ArgumentList with spaces. Passing the '|'-separated
    # profile list here splits it into stray positional tokens that poison -Tag,
    # so hand it to the elevated process through an inherited env var instead.
    $env:OKVM_PROFILES = $Profiles
    $a = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$PSCommandPath`"",
           "-UrlTimeout", "$UrlTimeout", "-WaitSecs", "$WaitSecs",
           "-WifiName", "`"$WifiName`"")
    if ($NoWait) { $a += "-NoWait" }
    if ($AllowWifi) { $a += "-AllowWifi" }
    if ($UseIcs) { $a += "-UseIcs" }
    if ($NoStopOnPass) { $a += "-NoStopOnPass" }
    if ($Confirm) { $a += "-Confirm" }
    if ($Quick) { $a += "-Quick" }
    if ($Tag) { $a += @("-Tag", "`"$Tag`"") }
    $p = Start-Process -FilePath "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" `
                       -ArgumentList $a -Verb RunAs -PassThru -Wait
    exit $p.ExitCode
}

$here = Split-Path -Parent $PSCommandPath
# probe_win.ps1, ics_setup.ps1 and tap_bridge.ps1 all put state/logs in <repo>\logs.
$root = Split-Path -Parent (Split-Path -Parent $here)
$probe = Join-Path $here "probe_win.ps1"
$setup = Join-Path $here $(if ($UseIcs) { "ics_setup.ps1" } else { "tap_bridge.ps1" })
$stateName = if ($UseIcs) { "ics_state.json" } else { "tap_bridge_state.json" }
$statePath = Join-Path $root "logs\$stateName"
$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$trace = Join-Path $root "logs\probe_tap_$stamp.log"
New-Item -ItemType Directory -Force (Join-Path $root "logs") | Out-Null
Start-Transcript -Path $trace -Force | Out-Null
Write-Host "TAP probe trace: $trace ($(if ($UseIcs) { 'ICS/NAT' } else { 'bridge' }))"

$ok = $false
try {
    if (-not $UseIcs) {
        $nic = Get-NetAdapter -Name $WifiName -ErrorAction SilentlyContinue
        $wireless = if ($nic) { $nic.InterfaceDescription -match "Wireless|802\.11|Wi-Fi" } else { $true }
        if ($wireless -and -not $AllowWifi) {
            throw "'$WifiName' is Wi-Fi: bridging it drops the AP association and the guest cannot get DHCP. Use -UseIcs (IP NAT, no bridge), or -AllowWifi to force bridging."
        }
        # A previous failed run can leave a bridge with no state file.
        $bridges = @(netsh bridge list 2>&1 | ForEach-Object {
            $m = [regex]::Match("$_", '\{[0-9a-fA-F-]{36}\}')
            if ($m.Success) { $m.Value }
        })
        if (-not (Test-Path $statePath) -and $bridges.Count) {
            Write-Host "orphan bridge found ($($bridges -join ', ')) - cleaning up"
            & $setup -Action Cleanup -WifiName $WifiName
        }
        & $setup -Action Setup -WifiName $WifiName
    } else {
        & $setup -Action Setup -PublicName $WifiName
    }

    $st = if (Test-Path $statePath) { Get-Content -Raw $statePath | ConvertFrom-Json } else { $null }
    $addr = if ($UseIcs) { $st.private_ip } else { $st.bridge_ip }
    if (-not $st -or -not $addr) {
        throw "TAP adapter got no address - the guest cannot get DHCP on this path"
    }

    & $probe -Tap -UrlTimeout $UrlTimeout -WaitSecs $WaitSecs -Profiles $Profiles `
             -Tag $Tag -NoWait:$NoWait -NoStopOnPass:$NoStopOnPass
    $ok = $true
} catch {
    Write-Host "L2 probe failed: $($_.Exception.Message)"
    Write-Host $_.InvocationInfo.PositionMessage
} finally {
    try { & $setup -Action Restore } catch { Write-Host "restore failed: $($_.Exception.Message)" }
    Stop-Transcript | Out-Null
}
if (-not $ok) { exit 1 }
