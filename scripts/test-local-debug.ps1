param([Parameter(Mandatory=$true)][string]$InstallImage)
$ErrorActionPreference = 'Stop'
$previous = $env:LOCALAPPDATA
$temp = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [IO.Path]::GetTempPath() }
$base = Join-Path $temp ('fluffos-debug-' + [guid]::NewGuid().ToString('N'))
$root = Join-Path $base 'suite'
$dir = Join-Path $base 'FluffOS/local-debug'
$runner = (Resolve-Path "$InstallImage/bin/lpcprj.exe").Path
$client = (Resolve-Path "$InstallImage/bin/lpccp.exe").Path
$config = "$root/etc/config.test"
$child = $null
try {
    $env:LOCALAPPDATA = $base
    New-Item -Type Directory $dir -Force | Out-Null
    Copy-Item "$PSScriptRoot/../testsuite" $root -Recurse
    $gamePort = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,0)
    $debugPort = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,0)
    $gamePort.Start()
    $debugPort.Start()
    $port = $gamePort.LocalEndpoint.Port
    $dap = $debugPort.LocalEndpoint.Port
    $text = (Get-Content $config -Raw) -replace '(?m)^external_.*$', '' -replace '(?m)^mud ip .*$', 'mud ip : 127.0.0.1'
    $text = $text -replace '(?m)^port number .*$', "port number : $port" -replace '(?m)^mudlib directory .*$', 'mudlib directory : ../'
    $text = $text -replace '(?m)^websocket http dir .*$', 'websocket http dir : /'
    [IO.File]::WriteAllText($config,$text)
    $hash = (Get-FileHash $config).Hash
    $opt = @{config=$config;project=$base;port=$dap;directories=@('single');allow=@('compile');heartbeat='data/pulse'}
    $settings = "$dir/settings.json"
    [IO.File]::WriteAllText($settings,($opt|ConvertTo-Json))
    & $runner $config 2>&1 | Out-Null
    if (!$LASTEXITCODE -or (Test-Path "$dir/grant.json")) { throw 'Accepted mismatched project' }
    $opt.project = $root
    [IO.File]::WriteAllText($settings,($opt|ConvertTo-Json))
    $gamePort.Stop()
    $debugPort.Stop()
    $child = Start-Process $runner -ArgumentList ('"'+$config+'"') -PassThru -WindowStyle Hidden -RedirectStandardOutput "$base/out" -RedirectStandardError "$base/err"
    for ($i=0; $i -lt 200 -and !(Test-Path "$dir/grant.json"); $i++) {
        if ($child.HasExited) { throw 'Launcher exited before registration' }
        Start-Sleep -Milliseconds 100
    }
    $grant = (Get-Content "$dir/grant.json" -Raw|ConvertFrom-Json).instances.dev
    # Registration happens at CreateProcess, before the VM and compiler are ready.
    $deadline = [DateTime]::UtcNow.AddSeconds(90)
    do {
        Start-Sleep -Milliseconds 250
        if ($child.HasExited -or [DateTime]::UtcNow -gt $deadline) {
            Get-Content "$base/out","$base/err" -Tail 15 | Where-Object {$_ -notmatch 'password|token'}
            throw 'VM did not finish initializing'
        }
    } until ([Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners() |
        Where-Object { $_.Port -eq $dap -and $_.Address.Equals([Net.IPAddress]::Loopback) })
    $driver = Get-Process -Id $grant.pid
    if ($driver.Path -ne $grant.driver) { throw "Image mismatch: $($driver.Path) versus $($grant.driver)" }
    if ($driver.StartTime.ToFileTimeUtc().ToString() -ne $grant.started) { throw 'Incorrect driver start time' }
    if ($grant.debug.port -ne $dap -or $grant.debug.token.Length -ne 64) { throw 'Incorrect debug credentials' }
    if ((Get-FileHash $config).Hash -ne $hash) { throw 'Source configuration changed' }
    $runtime = Get-Content $grant.config -Raw
    if (!$runtime.Contains('debugger address : 127.0.0.1') -or !$runtime.Contains("debugger password : $($grant.debug.token)")) { throw 'Invalid runtime configuration' }
    & $runner $config 2>&1 | Out-Null
    if (!$LASTEXITCODE -or !(Test-Path $grant.config)) { throw 'Second launch replaced active credentials' }
    [IO.File]::WriteAllText("$root/single/local_probe.c","int value() { return 7; }")
    $reply = & $client --compile-only $config /single/local_probe.c
    if ($LASTEXITCODE) {
        Get-Content "$base/out","$base/err" -Tail 12 | Where-Object {$_ -notmatch 'password|token'}
        throw "Compile request failed ($LASTEXITCODE): $reply"
    }
    $driver.Kill()
    if (!$child.WaitForExit(10000) -or (Test-Path "$dir/grant.json") -or (Test-Path $grant.config)) { throw 'Session cleanup failed' }
    Write-Output 'Local debug registration, routing and cleanup passed'
} finally {
    if ($gamePort) { $gamePort.Stop() }
    if ($debugPort) { $debugPort.Stop() }
    $env:LOCALAPPDATA = $previous
    if ($child -and !$child.HasExited) { $child.Kill($true); $child.WaitForExit() }
    if ((Split-Path $base -Parent) -eq $temp.TrimEnd('\') -and (Split-Path $base -Leaf) -match '^fluffos-debug-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $base -Recurse -Force
    }
}
