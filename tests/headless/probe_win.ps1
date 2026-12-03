# VPN-off network probe for okernel — boots the ISO under Windows QEMU, records
# every stage of a real TLS fetch, and writes one consolidated log you can hand
# back for analysis.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\headless\probe_win.ps1
#   (or just double-click probe.bat in the repo root)
#
# What it records, in order:
#   * host-side control: TCP + TLS reachability of each target from THIS PC,
#     so we know whether the VPN is actually off and where the block sits;
#   * boot, wall-up, and the live `bw` posture (does desync say tspu?);
#   * per URL: DNS resolve, TCP SYN, ESTABLISHED, retransmits, bytes received,
#     parse, and the exact failure line if it dies;
#   * a packet capture (pcap) of the guest NIC for offline dissection.
#
# Logs land in <repo>\logs\probe_<stamp>.log  (+ .pcap and the raw serial log).
param(
    [string]$Qemu = "C:\Program Files\qemu\qemu-system-x86_64.exe",
    [string]$Accel = "whpx",
    [int]$Mem = 2048,
    [int]$Port = 45760,
    [string]$Iso = "",
    [string[]]$Urls = @("https://example.com/", "https://www.google.com/", "https://www.youtube.com/"),
    [int]$UrlTimeout = 75,
    [int]$BootTimeout = 90,
    [switch]$NoWait,                    # -NoWait to run even with the VPN on
    [switch]$Tap,                       # L2 passthrough via a bridged TAP (needed for desync)
    [string]$TapName = "outline-tap0",
    [int]$WaitSecs = 900,
    [string]$Profiles = "",            # '|'-separated desync specs to sweep against the blocked host
    [switch]$NoStopOnPass,             # keep sweeping after a PASS (repeatability checks)
    [string]$Tag = ""
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$script:started = Get-Date

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$iso = if ($Iso) { $Iso } else { Join-Path $root "kanarchy-desktop.iso" }
$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
if (-not $Tag) { $Tag = "probe_$stamp" }
$logs = Join-Path $root "logs"
New-Item -ItemType Directory -Force $logs | Out-Null
$LogPath = Join-Path $logs "$Tag.log"
$PcapPath = Join-Path $logs "$Tag.pcap"
$out = Join-Path $env:TEMP "okvm-win"
New-Item -ItemType Directory -Force $out | Out-Null
$serial = Join-Path $out "$Tag`_serial.log"
Remove-Item $LogPath, $PcapPath, $serial -ErrorAction SilentlyContinue
# Create the log without a BOM so it greps cleanly everywhere.
[System.IO.File]::WriteAllText($LogPath, "", (New-Object System.Text.UTF8Encoding($false)))

$script:stage = 0
$script:Utf8 = New-Object System.Text.UTF8Encoding($false)
function Append([string]$text) { [System.IO.File]::AppendAllText($LogPath, $text + "`r`n", $script:Utf8) }
function Say([string]$msg) {
    $line = "[{0:HH:mm:ss.fff}] {1}" -f (Get-Date), $msg
    Write-Host $line
    Append $line
}
function Section([string]$name) {
    Write-Host ""
    Append ""
    Append "=== $name ==="
    Write-Host "=== $name ==="
}
function Stage([string]$name) {
    $script:stage++
    Say ("STAGE {0}: {1}" -f $script:stage, $name)
}

function Read-Log {
    if (-not $script:serial -or -not (Test-Path $script:serial)) { return "" }
    $fs = [System.IO.File]::Open($script:serial, "Open", "Read", "ReadWrite")
    try { (New-Object System.IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Close() }
}

function Send-Keys([string]$s) {
    $map = @{ ' '='spc'; '/'='slash'; '.'='dot'; ':'='shift-semicolon'; '-'='minus'; "`n"='ret';
              '='='equal'; '_'='shift-minus'; '?'='shift-slash'; '&'='shift-7'; '%'='shift-5'; ','='comma' }
    $c = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $Port)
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
function Hmp([string[]]$cmds) {
    try {
        $c = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $Port)
        $w = New-Object System.IO.StreamWriter($c.GetStream())
        foreach ($m in $cmds) { $w.Write("$m`n"); $w.Flush(); Start-Sleep -Milliseconds 25 }
        Start-Sleep -Milliseconds 200; $c.Close()
    } catch { }
}
function Wait-Log([string]$pat, [int]$sec) {
    $t = [DateTime]::Now
    while (([DateTime]::Now - $t).TotalSeconds -lt $sec) {
        if ((Read-Log) -match $pat) { return $true }
        Start-Sleep -Milliseconds 250
    }
    return $false
}

# Navigate okai to one URL and grade what the serial log says about it.
function Probe-Url([string]$url, [int]$secs) {
    $h = ([Uri]$url).Host
    Stage "navigate $url"
    $pos = (Read-Log).Length
    Send-Keys ([string][char]27); Start-Sleep -Milliseconds 200
    Send-Keys "g"; Start-Sleep -Milliseconds 400
    Send-Keys ($url + "`n")
    $nav = [DateTime]::Now
    while (([DateTime]::Now - $nav).TotalSeconds -lt $secs) {
        $s = Read-Log
        if ($s.Length -gt $pos) {
            $c = $s.Substring($pos)
            if ($c -match "\[br\] (https |http )?parse: count=") { break }
            if ($c -match "\[okai\] error page:") { break }
            if ($c -match "triple fault|PAGE FAULT") { break }
        }
        Start-Sleep -Milliseconds 250
    }
    $elapsed = ([DateTime]::Now - $nav).TotalSeconds
    $s = Read-Log
    $c = if ($s.Length -gt $pos) { $s.Substring($pos) } else { "" }

    $syn     = Count-Match $c '\[tcp\] s\d+ SYN -> port (\d+)'
    $est     = Count-Match $c '\[tcp\] s\d+ ESTABLISHED'
    $rtx     = Count-Match $c 'retransmit #\d+'
    $giveup  = Count-Match $c 'retransmit give-up'
    $queued  = Count-Match $c '\[tls-net\] queued'
    $recvHits = [regex]::Matches($c, '\[(?:tls-net|http)\] received (\d+) bytes')
    $resp    = $recvHits.Count
    $recv    = 0
    foreach ($m in $recvHits) { $recv += [int]$m.Groups[1].Value }
    $parse   = First-Match $c '\[br\] (?:https|http) parse: count=(\d+)'
    $dnsfail = Count-Match $c "\[dns\] lookup failed"
    $dohdead = Count-Match $c "\[dns\] DoH unreachable"
    $tlsfail = First-Match $c '\[okai\] TLS connection failure \(reason=(\d+)\)'
    $certerr = First-Match $c '\[okai\] TLS cert failure \(reason=(\d+)\)'
    $errpage = First-Match $c '\[okai\] error page: (.*)$'

    $verdict = "UNKNOWN"
    if ($parse) { $verdict = "PASS" }
    # A SYN to the DoH resolver is still a SYN. Without this check a dead DoH
    # path is mislabeled as DPI eating the target's ClientHello.
    elseif ($dnsfail -gt 0 -and $dohdead -gt 0) { $verdict = "FAIL dns (DoH unreachable)" }
    elseif ($syn -eq 0 -and $dnsfail -gt 0) { $verdict = "FAIL dns" }
    elseif ($syn -eq 0) { $verdict = "FAIL no-syn (dns/route)" }
    elseif ($est -eq 0) { $verdict = "FAIL syn-blackholed (L3/L4 censorship)" }
    elseif ($tlsfail -or $certerr) { $verdict = "FAIL tls-blocked (DPI kills ClientHello)" }
    elseif ($errpage) { $verdict = "FAIL error-page" }
    else { $verdict = "FAIL tcp-ok-no-response" }

    Say ("guest {0,-32} verdict={1} syn={2} est={3} queued={4} resp={5} recv={6}B rtx={7} giveup={8} dnsfail={9} dohdead={10} tlsfail={11} cert={12} parse={13} t={14:N1}s" -f `
         $h, $verdict, $syn, $est, $queued, $resp, $recv, $rtx, $giveup, $dnsfail, $dohdead,
         ($tlsfail -replace "^$", "-"), ($certerr -replace "^$", "-"), ($parse -replace "^$", "-"), $elapsed)
    if ($errpage) { Say ("  error page: " + $errpage) }
    foreach ($ln in ($c -split "`n" | Where-Object { $_ -match "TLS connection failure|TLS cert failure|\[dns\] lookup failed|retransmit give-up|received \d+ bytes|parse: count=|error page|queued" } | Select-Object -First 12)) {
        Append ("    | " + $ln.TrimEnd())
    }
    return [pscustomobject]@{ url = $url; host = $h; verdict = $verdict; syn = $syn; est = $est; queued = $queued;
                             resp = $resp; recv = $recv; rtx = $rtx; tlsfail = $tlsfail; parse = $parse;
                             elapsed = $elapsed; profile = "" }
}

# ---- guest lifecycle ----------------------------------------------------------
$script:vm = $null
$script:session = 0
$script:serial = $serial
$script:pcap = $PcapPath

function Start-Guest {
    $script:session++
    $script:serial = Join-Path $out ("{0}_s{1}.log" -f $Tag, $script:session)
    $script:pcap = Join-Path $logs ("{0}_s{1}.pcap" -f $Tag, $script:session)
    Remove-Item $script:serial, $script:pcap -ErrorAction SilentlyContinue
    # Slirp reassembles TCP by sequence and erases desync; the TAP path passes
    # the guest's own frames to a bridge or ICS NAT without touching TCP.
    $netdev = if ($Tap) { "tap,id=net0,ifname=$TapName,script=no,downscript=no" }
              else { "user,id=net0" }
    Say ("netdev: " + $netdev)
    $qargs = @("-accel", $Accel, "-m", "$Mem", "-cdrom", $iso, "-boot", "d",
               "-vga", "virtio", "-display", "none", "-no-reboot",
               "-device", "e1000,netdev=net0", "-netdev", $netdev,
               "-object", "filter-dump,id=d0,netdev=net0,file=$($script:pcap)",
               "-serial", "file:$($script:serial)",
               "-monitor", "tcp:127.0.0.1:$Port,server,nowait")
    $script:vm = Start-Process -FilePath $Qemu -ArgumentList $qargs -PassThru -WindowStyle Hidden
    $t0 = [DateTime]::Now
    $booted = $false
    while (([DateTime]::Now - $t0).TotalSeconds -lt $BootTimeout) {
        if ($script:vm.HasExited) { break }
        if ((Read-Log).Contains("[mem] heap")) { $booted = $true; break }
        Start-Sleep -Milliseconds 300
    }
    if ($script:vm.HasExited) { throw "qemu exited before boot (accel '$Accel' unsupported? rerun with -Accel tcg)" }
    if (-not $booted) { throw "no boot within $BootTimeout s (see $(Split-Path -Leaf $script:serial))" }
    Say ("booted in {0:N1}s" -f ([DateTime]::Now - $t0).TotalSeconds)
    Start-Sleep -Seconds 4
    if ($Tap) {
        # e1000 boots with the slirp default 10.0.2.15/10.0.2.2. On a real
        # bridge those addresses are meaningless: ask the actual router.
        Send-Keys "dhcp`n"
        if (-not (Wait-Log '\[w\] dhcp: address' 20)) {
            throw "guest got no DHCP lease on the TAP - check the bridge/ICS setup (bare metal is the fallback)"
        }
        $lease = ((Read-Log) -split "`n" | Where-Object { $_ -match '\[w\] dhcp: address' } | Select-Object -Last 1)
        Say ("guest dhcp: " + $lease.Trim())
    }
    if (Wait-Log "\[bw\] wall up" 30) { Say "blackwall: up" } else { Say "blackwall: NOT up (continuing)" }
    Start-Sleep -Seconds 1
}

function Stop-Guest {
    if ($script:vm -and -not $script:vm.HasExited) {
        Hmp @("quit")           # clean exit so QEMU flushes the pcap
        $t = [DateTime]::Now
        while (-not $script:vm.HasExited -and ([DateTime]::Now - $t).TotalSeconds -lt 8) { Start-Sleep -Milliseconds 200 }
        if (-not $script:vm.HasExited) { Stop-Process -Id $script:vm.Id -Force -ErrorAction SilentlyContinue }
    }
    $script:vm = $null
    Start-Sleep -Milliseconds 500
}

function Get-Posture {
    $pos0 = (Read-Log).Length
    Send-Keys "bw`n"
    Start-Sleep -Seconds 2
    Send-Keys "bw log`n"
    Start-Sleep -Seconds 2
    $s = Read-Log
    $chunk = if ($s.Length -gt $pos0) { $s.Substring($pos0) } else { "" }
    $tier = (($chunk -split "`n") | Where-Object { $_ -match "blackwall: tier" } | Select-Object -First 1)
    if ($tier) { Say ("wall: " + $tier.Trim()) }
    foreach ($ln in ($chunk -split "`n" | Where-Object { $_ -match "wall log:|drop:|refus|diverg" } | Select-Object -First 20)) {
        Append ("    | " + $ln.TrimEnd())
    }
    $pl = (($chunk -split "`n") | Where-Object { $_ -match "^\s*desync:" } | Select-Object -First 1)
    if (-not $pl) { return "(no desync line)" }
    return $pl.Trim()
}

function Open-Okai {
    Send-Keys "nettrace`n"
    Start-Sleep -Seconds 1
    Send-Keys "okai`n"
    if (-not (Wait-Log "home rendered" 60)) { throw "okai did not open" }
    Start-Sleep -Seconds 2
}

# ---- host-side controls -------------------------------------------------------
function Test-Tcp([string]$HostName, [int]$P = 443, [int]$Ms = 6000) {
    $tcp = New-Object System.Net.Sockets.TcpClient
    try {
        $ar = $tcp.BeginConnect($HostName, $P, $null, $null)
        if (-not $ar.AsyncWaitHandle.WaitOne($Ms)) { return "tcp-timeout" }
        $tcp.EndConnect($ar)
        return "tcp-ok"
    } catch { return ("tcp-err: " + $_.Exception.Message) }
    finally { $tcp.Close() }
}
function Test-Tls([string]$HostName, [int]$P = 443, [int]$Ms = 9000) {
    # The handshake runs in a child process: the certificate callback has to run
    # on a thread with a runspace, and the job can be killed on timeout.
    $sb = {
        param($H, $Port, $TcpMs)
        $tcp = New-Object System.Net.Sockets.TcpClient
        try {
            $ar = $tcp.BeginConnect($H, $Port, $null, $null)
            if (-not $ar.AsyncWaitHandle.WaitOne($TcpMs)) { return "tcp-timeout" }
            $tcp.EndConnect($ar)
            $cb = [System.Net.Security.RemoteCertificateValidationCallback] { param($a, $b, $c, $d) $true }
            $ssl = New-Object System.Net.Security.SslStream($tcp.GetStream(), $false, $cb)
            $ssl.AuthenticateAsClient($H)
            return ("tls-ok " + $ssl.SslProtocol)
        } catch {
            return ("tls-err: " + $_.Exception.GetBaseException().Message)
        } finally { $tcp.Close() }
    }
    $j = Start-Job -ScriptBlock $sb -ArgumentList $HostName, $P, $Ms
    $null = Wait-Job $j -Timeout ([Math]::Ceiling($Ms / 1000) + 2)
    if ($j.State -eq "Completed") { $r = Receive-Job $j } else { Stop-Job $j; $r = "tls-timeout" }
    Remove-Job $j -Force -ErrorAction SilentlyContinue
    if ($r -is [array]) { $r = ($r -join " ") }
    return $r
}
function Test-Dns([string]$HostName) {
    try {
        $a = @([System.Net.Dns]::GetHostAddresses($HostName) | ForEach-Object { $_.IPAddressToString })
        if ($a.Count -gt 4) { $a = $a[0..3] }
        return (($a) -join ",")
    } catch { return "dns-fail: " + $_.Exception.Message }
}

# ---- gather per-URL evidence from a serial chunk ------------------------------
function Count-Match([string]$text, [string]$pat) { ([regex]::Matches($text, $pat)).Count }
function First-Match([string]$text, [string]$pat) {
    $m = [regex]::Match($text, $pat)
    if ($m.Success) { return $m.Groups[1].Value } else { return "" }
}

try {
    Section "okernel vpn-off probe"
    Say "started     : $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
    Say "iso         : $iso"
    Say "qemu        : $Qemu"
    Say "accel/mem   : $Accel / $Mem MB"
    Say "log         : $LogPath"
    Say "pcap        : $PcapPath"
    Say "host        : $env:COMPUTERNAME"
    if (-not (Test-Path $Qemu)) { throw "qemu not found at '$Qemu' (pass -Qemu <path>)" }
    if (-not (Test-Path $iso)) { throw "iso not found at '$iso' (build it first: make kanarchy-desktop.iso)" }

    Section "host network state (is the VPN off?)"
    $adapters = Get-NetAdapter -ErrorAction SilentlyContinue | Where-Object { $_.Status -eq "Up" }
    foreach ($a in $adapters) { Say ("adapter up  : {0} | {1}" -f $a.Name, $a.InterfaceDescription) }
    $def = Get-NetRoute -DestinationPrefix "0.0.0.0/0" -ErrorAction SilentlyContinue | Sort-Object RouteMetric | Select-Object -First 2
    foreach ($r in $def) { Say ("default route: {0} via {1} metric {2}" -f $r.DestinationPrefix, $r.NextHop, $r.RouteMetric) }

    $yt = $Urls | Where-Object { $_ -match "youtube" } | Select-Object -First 1
    $ytHost = if ($yt) { ([Uri]$yt).Host } else { "" }
    $hostRes = @{}
    $censored = $false
    $round = 0
    while ($true) {
        $round++
        foreach ($u in $Urls) {
            $h = ([Uri]$u).Host
            $dns = Test-Dns $h
            $tcp = Test-Tcp $h
            $tls = Test-Tls $h
            $hostRes[$h] = @{ dns = $dns; tcp = $tcp; tls = $tls }
            Say ("host {0,-22} dns={1} | {2} | {3}" -f $h, $dns, $tcp, $tls)
        }
        if (-not $ytHost) { $censored = $true; break }
        $r = $hostRes[$ytHost]
        if ($r.tls -notlike "tls-ok*") {
            $censored = $true
            if ($r.tcp -eq "tcp-ok") { Say "host verdict: TCP to $ytHost works, TLS does not -> censored path (DPI). Good." }
            else { Say "host verdict: TCP to $ytHost is blackholed -> censored path (IP-level). Good." }
            break
        }
        if ($NoWait) {
            Say "host verdict: TLS to $ytHost COMPLETED -> VPN is still ON; the guest result will prove nothing."
            break
        }
        if (([DateTime]::Now - $script:started).TotalSeconds -ge $WaitSecs) {
            Say "host verdict: still not censored after $WaitSecs s; running anyway (results are meaningless with the VPN up)."
            break
        }
        Say "VPN still ON (host TLS to $ytHost completed). TURN THE VPN OFF NOW - waiting, will start by itself..."
        Start-Sleep -Seconds 6
    }

    $profList = @()
    if ($Profiles) { $profList = @($Profiles -split '\|' | ForEach-Object { $_.Trim() } | Where-Object { $_ }) }
    $results = @()
    if ($profList.Count -gt 0) {
        # Sweep: one VM per profile (the shell is the only place `bw desync`
        # can be typed, and okai owns the keyboard once it opens). One control
        # fetch first, then each profile against the blocked host.
        Say ("sweeping {0} profiles: {1}" -f $profList.Count, ($profList -join " | "))
        $probeUrl = ($Urls | Where-Object { $_ -match "youtube" } | Select-Object -First 1)
        if (-not $probeUrl) { $probeUrl = $Urls[-1] }

        Section "control run (boot profile)"
        Start-Guest
        $posture = Get-Posture; Say "posture: $posture"
        Open-Okai
        $results += Probe-Url $Urls[0] $UrlTimeout
        Stop-Guest

        $hit = ""
        foreach ($prof in $profList) {
            Section "profile [$prof]"
            Start-Guest
            Send-Keys ("bw desync " + $prof + "`n")
            Start-Sleep -Milliseconds 1500
            $posture = Get-Posture
            Say "posture: $posture"
            Open-Okai
            $r = Probe-Url $probeUrl $UrlTimeout
            $r.profile = $prof
            $results += $r
            Say ("PROFILE [{0}] => {1}" -f $prof, $r.verdict)
            Stop-Guest
            if ($r.verdict -eq "PASS") {
                $hit = $prof
                Say ("PASS with profile: " + $prof)
                if (-not $NoStopOnPass) { break }
            }
        }
        if (-not $hit) { Say "no profile in the list beat the block" }
    } else {
        Section "booting the guest"
        Start-Guest
        $posture = Get-Posture; Say "posture: $posture"
        Open-Okai
        Section "guest navigations"
        foreach ($u in $Urls) { $results += Probe-Url $u $UrlTimeout }
    }

    Section "summary"
    Append ("booted=yes posture=" + $posture)
    foreach ($r in $results) {
        Append ("stage host={0} profile=[{1}] verdict={2} syn={3} est={4} queued={5} resp={6} recv={7}B rtx={8} tlsfail={9} parse={10} t={11:N1}s" -f `
            $r.host, $r.profile, $r.verdict, $r.syn, $r.est, $r.queued, $r.resp, $r.recv, $r.rtx, ($r.tlsfail -replace "^$", "-"), ($r.parse -replace "^$", "-"), $r.elapsed)
    }
    $worst = $results | Where-Object { $_.url -match "youtube" } | Select-Object -Last 1
    if (-not $worst) { $worst = $results | Where-Object { $_.verdict -eq "PASS" } | Select-Object -Last 1 }
    if (-not $worst) { $worst = $results[-1] }
    $diag = "no data"
    if ($worst) {
        $h = $worst.host
        $via = if ($worst.profile) { " with profile [$($worst.profile)]" } else { "" }
        switch -Regex ($worst.verdict) {
            "PASS"            { $diag = "$h loaded over TLS$via" }
            "dns"             { $diag = "DNS is failing: the wall's DoH path or the resolver is blocked" }
            "no-syn"          { $diag = "no SYN left the guest: DNS resolved nothing usable, or routing is broken" }
            "syn-blackholed"  { $diag = "SYN sent, no SYN-ACK: censorship is dropping the TCP connect (IP/port block)" }
            "tls-blocked"     { $diag = "TCP connected, TLS died: the ClientHello is being killed in flight (DPI). This is what desync must fix" }
            "error-page"      { $diag = "TCP+TLS reached the site but the page errored (see error page line)" }
            "tcp-ok-no-response" { $diag = "TCP connected and the ClientHello went out, but nothing came back: DPI ate the handshake" }
        }
    }
    Say ("DIAGNOSIS: " + $diag)
    $pcapLen = 0
    if (Test-Path $script:pcap) { $pcapLen = (Get-Item $script:pcap).Length }
    Say ("pcap bytes (last session): $pcapLen")

    Section "serial tail (last 120 lines)"
    $tail = (Read-Log) -split "`n" | Select-Object -Last 120
    Append ($tail -join "`r`n")

    Section "done"
    Say "full serial log: $($script:serial)"
    Say "consolidated   : $LogPath"
    Say "pcaps          : $logs\$Tag`_s*.pcap"
    Say "You can turn the VPN back on now."
} catch {
    Section "ERROR"
    Say ("probe aborted: " + $_.Exception.Message)
    Say ("at: " + $_.InvocationInfo.PositionMessage)
    if (Test-Path $script:serial) {
        Section "serial tail (last 80 lines)"
        $tail = (Read-Log) -split "`n" | Select-Object -Last 80
        Append ($tail -join "`r`n")
    }
} finally {
    Stop-Guest
    Say ("log saved: " + $LogPath)
}
