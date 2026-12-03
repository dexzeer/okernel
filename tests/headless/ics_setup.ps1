# Sets up Internet Connection Sharing (ICS) from the Wi-Fi NIC to the TAP
# adapter. Unlike a network bridge, ICS is an IP NAT: it does not reassemble
# TCP, so the guest's desync segments reach TSPU unchanged. It also leaves the
# Wi-Fi association alone.
#
#   powershell -ExecutionPolicy Bypass -File tests\headless\ics_setup.ps1 -Action Setup
#   powershell -ExecutionPolicy Bypass -File tests\headless\ics_setup.ps1 -Action Restore
#   powershell -ExecutionPolicy Bypass -File tests\headless\ics_setup.ps1 -Action Status
param(
    [Parameter(Mandatory = $true)][ValidateSet("Setup", "Restore", "Status")][string]$Action,
    [string]$PublicName = "Wi-Fi",                 # the internet-facing NIC
    [string]$PrivateName = "outline-tap0",         # the NIC QEMU attaches to
    [int]$WaitSecs = 45
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    (New-Object Security.Principal.WindowsPrincipal($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}
if (-not (Test-Admin)) {
    $a = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $PSCommandPath, "-Action", $Action,
           "-PublicName", $PublicName, "-PrivateName", $PrivateName, "-WaitSecs", "$WaitSecs")
    $p = Start-Process -FilePath "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" `
                       -ArgumentList $a -Verb RunAs -PassThru -Wait
    exit $p.ExitCode
}

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$statePath = Join-Path $root "logs\ics_state.json"
New-Item -ItemType Directory -Force (Split-Path $statePath) | Out-Null
$mgr = New-Object -ComObject HNetCfg.HNetShare

function Find-Conn([string]$name) {
    foreach ($c in $mgr.EnumEveryConnection) {
        $p = $mgr.NetConnectionProps($c)
        if ($p.Name -eq $name) { return $c }
    }
    throw "network connection '$name' not found in ICS manager"
}
function Get-Cfg($conn) { $mgr.INetSharingConfigurationForINetConnection($conn) }
function Get-Addr([string]$name) {
    $a = Get-NetAdapter -Name $name -ErrorAction SilentlyContinue
    if (-not $a) { return "" }
    $ips = @(Get-NetIPAddress -InterfaceIndex $a.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue |
             Where-Object { $_.IPAddress -notlike "169.254.*" })
    if ($ips.Count) { return $ips[0].IPAddress } else { return "" }
}
function Wait-Addr([string]$name, [int]$secs) {
    $t = [DateTime]::Now
    while (([DateTime]::Now - $t).TotalSeconds -lt $secs) {
        $a = Get-Addr $name
        if ($a) { return $a }
        Start-Sleep -Seconds 2
    }
    return ""
}

switch ($Action) {
    "Status" {
        foreach ($name in @($PublicName, $PrivateName)) {
            try {
                $cfg = Get-Cfg (Find-Conn $name)
                "{0}: sharing={1} type={2} ip={3}" -f $name, $cfg.SharingEnabled, $cfg.SharingConnectionType, (Get-Addr $name)
            } catch { "$name : $($_.Exception.Message)" }
        }
        if (Test-Path $statePath) { "saved state: $statePath" }
    }
    "Setup" {
        if (Test-Path $statePath) { throw "ICS state already exists - run -Restore first" }
        $pub = Find-Conn $PublicName
        $priv = Find-Conn $PrivateName
        $pubCfg = Get-Cfg $pub
        $privCfg = Get-Cfg $priv
        $pubNic = Get-NetAdapter -Name $PublicName -ErrorAction SilentlyContinue
        if (-not $pubNic -or $pubNic.Status -ne "Up") { throw "'$PublicName' is not up" }

        $state = [ordered]@{
            public = $PublicName
            private = $PrivateName
            public_was = $pubCfg.SharingEnabled
            public_type = $pubCfg.SharingConnectionType
            private_was = $privCfg.SharingEnabled
            private_type = $privCfg.SharingConnectionType
            private_ip_was = Get-Addr $PrivateName
            created = (Get-Date).ToString("o")
        }
        [IO.File]::WriteAllText($statePath, ($state | ConvertTo-Json -Compress),
                                (New-Object Text.UTF8Encoding($false)))

        Write-Host "enabling ICS: $PublicName (public) -> $PrivateName (private)"
        if ($privCfg.SharingEnabled) { $privCfg.DisableSharing() }
        if ($pubCfg.SharingEnabled) { $pubCfg.DisableSharing() }
        $pubCfg.EnableSharing(0)      # 0 = ICS_PUBLIC (internet)
        $privCfg.EnableSharing(1)     # 1 = ICS_PRIVATE (home)
        $ip = Wait-Addr $PrivateName $WaitSecs
        $state.private_ip = $ip
        [IO.File]::WriteAllText($statePath, ($state | ConvertTo-Json -Compress),
                                (New-Object Text.UTF8Encoding($false)))
        if (-not $ip) { Write-Warning "$PrivateName got no ICS address; guest DHCP will fail" }
        else { Write-Host "$PrivateName ICS address: $ip" }
        Write-Host "state saved: $statePath"
        Write-Host "ALWAYS run -Restore when finished."
    }
    "Restore" {
        if (-not (Test-Path $statePath)) { throw "no saved ICS state at $statePath" }
        $state = Get-Content -Raw $statePath | ConvertFrom-Json
        $pubCfg = Get-Cfg (Find-Conn $state.public)
        $privCfg = Get-Cfg (Find-Conn $state.private)
        if ($privCfg.SharingEnabled) { $privCfg.DisableSharing() }
        if ($pubCfg.SharingEnabled) { $pubCfg.DisableSharing() }
        if ($state.public_was) { $pubCfg.EnableSharing([int]$state.public_type) }
        if ($state.private_was) { $privCfg.EnableSharing([int]$state.private_type) }

        $nic = Get-NetAdapter -Name $state.private -ErrorAction SilentlyContinue
        if ($nic) {
            foreach ($ip in @(Get-NetIPAddress -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue)) {
                Remove-NetIPAddress -IPAddress $ip.IPAddress -InterfaceIndex $nic.ifIndex -Confirm:$false -ErrorAction SilentlyContinue
            }
            if ($state.private_ip_was) {
                New-NetIPAddress -IPAddress $state.private_ip_was -PrefixLength 24 -InterfaceIndex $nic.ifIndex -ErrorAction SilentlyContinue | Out-Null
            }
        }
        Remove-Item $statePath -Force
        Write-Host "ICS restored"
    }
}
