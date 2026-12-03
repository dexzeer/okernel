# Bridges the Wi-Fi NIC to the TAP adapter so QEMU can use L2 passthrough.
# Slirp reassembles TCP by sequence and silently removes desync; a bridged TAP
# carries the guest's real frames to the router and on to TSPU.
#
#   powershell -ExecutionPolicy Bypass -File tests\headless\tap_bridge.ps1 -Setup
#   powershell -ExecutionPolicy Bypass -File tests\headless\tap_bridge.ps1 -Restore
#   powershell -ExecutionPolicy Bypass -File tests\headless\tap_bridge.ps1 -Cleanup
#
# All verbs self-elevate. State (bridge GUID, original Wi-Fi IP) is saved to
# logs\tap_bridge_state.json so -Restore can undo the change exactly.
param(
    [Parameter(Mandatory = $true)][ValidateSet("Setup", "Restore", "Cleanup", "Status")][string]$Action,
    [string]$WifiName = "Wi-Fi",
    [string]$TapName = "outline-tap0",
    [int]$WaitSecs = 120
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    (New-Object Security.Principal.WindowsPrincipal($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}
if (-not (Test-Admin)) {
    $args = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $PSCommandPath, "-Action", $Action,
              "-WifiName", $WifiName, "-TapName", $TapName, "-WaitSecs", "$WaitSecs")
    $p = Start-Process -FilePath "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" `
                       -ArgumentList $args -Verb RunAs -PassThru -Wait
    exit $p.ExitCode
}

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$statePath = Join-Path $root "logs\tap_bridge_state.json"
New-Item -ItemType Directory -Force (Split-Path $statePath) | Out-Null

# netsh bridge destroy wants the GUID exactly as printed by 'netsh bridge list',
# i.e. wrapped in braces. Return that form everywhere.
function Get-Bridges {
    $out = netsh bridge list 2>&1
    foreach ($line in $out) {
        $m = [regex]::Match("$line", '\{?[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\}?')
        if ($m.Success) { "{" + $m.Value.Trim('{', '}') + "}" }
    }
}
function Remove-Bridge([string]$guid) {
    Write-Host "destroying bridge $guid"
    $out = netsh bridge destroy $guid 2>&1
    $out | ForEach-Object { Write-Host "  $_" }
    if (@(Get-Bridges) -contains $guid) { throw "failed to destroy bridge $guid" }
}
function Wait-Ip([string]$name, [int]$secs) {
    $t = [DateTime]::Now
    while (([DateTime]::Now - $t).TotalSeconds -lt $secs) {
        $a = Get-NetAdapter -Name $name -ErrorAction SilentlyContinue
        if ($a -and $a.Status -eq "Up") {
            $ip = Get-NetIPAddress -InterfaceIndex $a.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue |
                  Where-Object { $_.IPAddress -notlike "169.254.*" } | Select-Object -First 1
            $gw = Get-NetRoute -InterfaceIndex $a.ifIndex -DestinationPrefix "0.0.0.0/0" -ErrorAction SilentlyContinue |
                  Select-Object -First 1
            if ($ip -and $gw) { return ("{0} gw {1}" -f $ip.IPAddress, $gw.NextHop) }
        }
        Start-Sleep -Seconds 2
    }
    return ""
}
function Restore-Wifi([string]$name) {
    $wifi = Get-NetAdapter -Name $name -ErrorAction SilentlyContinue
    if ($wifi) {
        Restart-NetAdapter -Name $name -ErrorAction SilentlyContinue
        $ip = Wait-Ip $name $WaitSecs
        if ($ip) { Write-Host "$name restored: $ip" }
        else { Write-Warning "$name has no IP yet - reconnect manually" }
    }
}

switch ($Action) {
    "Status" {
        $bridges = @(Get-Bridges)
        "bridges: $(if ($bridges.Count) { $bridges -join ', ' } else { 'none' })"
        Get-NetAdapter | Where-Object { $_.Name -in @($WifiName, $TapName) -or $_.Name -like "Network Bridge*" } |
                          Select-Object Name, Status, MacAddress | Format-Table -AutoSize
        if (Test-Path $statePath) { "saved state: $statePath" }
    }
    "Setup" {
        $existing = @(Get-Bridges)
        if ($existing.Count) { throw "bridge already exists: $($existing -join ', ') - run -Cleanup first" }
        $wifi = Get-NetAdapter -Name $WifiName -ErrorAction SilentlyContinue
        $tap  = Get-NetAdapter -Name $TapName -ErrorAction SilentlyContinue
        if (-not $wifi -or $wifi.Status -ne "Up") { throw "adapter '$WifiName' is not up" }
        if (-not $tap) { throw "TAP adapter '$TapName' not found" }

        $before = Get-NetIPAddress -InterfaceIndex $wifi.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue |
                  Select-Object -First 1
        $state = [ordered]@{
            wifi          = $WifiName
            tap           = $TapName
            wifi_ip       = if ($before) { $before.IPAddress } else { "" }
            created       = (Get-Date).ToString("o")
        }
        [IO.File]::WriteAllText($statePath, ($state | ConvertTo-Json -Compress),
                                (New-Object Text.UTF8Encoding($false)))

        $beforeBridges = @(Get-Bridges)
        Write-Host "creating bridge: $WifiName + $TapName"
        $out = netsh bridge create $WifiName $TapName 2>&1
        $out | ForEach-Object { Write-Host "  $_" }
        $guid = @(Get-Bridges) | Where-Object { $_ -notin $beforeBridges } | Select-Object -First 1
        if (-not $guid) { throw "bridge was not created (see netsh output above)" }
        $state.bridge_guid = $guid
        [IO.File]::WriteAllText($statePath, ($state | ConvertTo-Json -Compress),
                                (New-Object Text.UTF8Encoding($false)))

        $bridgeNic = Get-NetAdapter | Where-Object { $_.Name -like "Network Bridge*" } |
                     Select-Object -First 1
        $ip = if ($bridgeNic) { Wait-Ip $bridgeNic.Name $WaitSecs } else { "" }
        $state.bridge_ip = $ip
        [IO.File]::WriteAllText($statePath, ($state | ConvertTo-Json -Compress),
                                (New-Object Text.UTF8Encoding($false)))
        if (-not $ip) {
            Write-Warning "bridge has no DHCP lease after ${WaitSecs}s; this NIC/AP may not support bridging"
        } else {
            Write-Host "bridge IP: $ip"
        }
        Write-Host "bridge GUID: $guid"
        Write-Host "state saved: $statePath"
        Write-Host "ALWAYS run -Restore when finished."
    }
    "Restore" {
        if (-not (Test-Path $statePath)) { throw "no saved bridge state at $statePath" }
        $state = Get-Content -Raw $statePath | ConvertFrom-Json
        $guid = $state.bridge_guid
        if ($guid -and @(Get-Bridges) -contains $guid) { Remove-Bridge $guid }
        Remove-Item $statePath -Force
        Restore-Wifi $state.wifi
        Write-Host "bridge removed"
    }
    "Cleanup" {
        # Recovery for a bridge left behind when Restore could not destroy it.
        foreach ($guid in @(Get-Bridges)) { Remove-Bridge $guid }
        Remove-Item $statePath -Force -ErrorAction SilentlyContinue
        Restore-Wifi $WifiName
        Write-Host "cleanup done"
    }
}
