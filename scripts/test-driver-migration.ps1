param(
    [Parameter(Mandatory = $true)][string]$DriverPath,
    [Parameter(Mandatory = $true)][string]$ClientPath,
    [Parameter(Mandatory = $true)][string]$LegacyDriverPath,
    [Parameter(Mandatory = $true)][string]$SuiteTemplate,
    [Parameter(Mandatory = $true)][string]$OutputDir,
    [int]$PortBase = 43200
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$DriverPath = (Resolve-Path -LiteralPath $DriverPath).Path
$ClientPath = (Resolve-Path -LiteralPath $ClientPath).Path
$LegacyDriverPath = (Resolve-Path -LiteralPath $LegacyDriverPath).Path
$SuiteTemplate = (Resolve-Path -LiteralPath $SuiteTemplate).Path
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$OutputDir = (Resolve-Path -LiteralPath $OutputDir).Path
$suite = Join-Path $OutputDir ('suite-' + [guid]::NewGuid().ToString('N'))
Copy-Item -LiteralPath $SuiteTemplate -Destination $suite -Recurse
$configPath = Join-Path $suite 'etc/config.test'
$config = [IO.File]::ReadAllText($configPath)
$config = $config -replace '(?m)^mud ip\s*:.*$', 'mud ip : 127.0.0.1'
$config = $config -replace '(?m)^port number\s*:.*$', ('port number : ' + $PortBase)
$config = $config -replace '(?m)^external_port_\d+.*(?:\r?\n|$)', ''
$config = $config -replace '(?m)^websocket http dir\s*:.*$', 'websocket http dir : /'
[IO.File]::WriteAllText($configPath, $config, [Text.UTF8Encoding]::new($false))
New-Item -ItemType Directory -Force -Path (Join-Path $suite 'data') | Out-Null
[IO.File]::WriteAllText((Join-Path $suite 'clone/migration_save_probe.lpc'), @'
int marker;
mapping payload;

void create() {
  string phase = read_file("/data/migration_phase");
  if (phase == "restore") {
    int restored = restore_object("/data/migration_save_probe");
    write_file("/data/migration_result", sprintf("RESTORE_RESULT:%d:%d:%s\n", restored, marker, efun::json_encode(payload)), 1);
    return;
  }
  marker = to_int(phase);
  payload = (["中文": "存档兼容", "nested": ({1, 2.5, (["ok": 1])}), "marker": marker]);
  write_file("/data/migration_result", sprintf("SAVE_RESULT:%d\n", save_object("/data/migration_save_probe")), 1);
}
'@, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $suite 'clone/migration_bad_syntax.lpc'), 'void broken( {')

$script:probeProcess = $null
$script:probeNumber = 0
function Stop-Probe {
    if ($script:probeProcess -and !$script:probeProcess.HasExited) {
        Stop-Process -Id $script:probeProcess.Id
        $script:probeProcess.WaitForExit()
    }
    $script:probeProcess = $null
}
function Start-Probe([string]$binary) {
    Stop-Probe
    $script:probeNumber++
    $stdout = Join-Path $OutputDir ('driver-' + $script:probeNumber + '.log')
    $stderr = Join-Path $OutputDir ('driver-' + $script:probeNumber + '.err.log')
    $script:probeProcess = Start-Process -FilePath $binary -ArgumentList ('"' + $configPath + '"') -WorkingDirectory $suite -RedirectStandardOutput $stdout -RedirectStandardError $stderr -WindowStyle Hidden -PassThru
    for ($i = 0; $i -lt 100; $i++) {
        if ($script:probeProcess.HasExited) { throw "Probe driver exited; see $stdout and $stderr" }
        $startupLog = [string](Get-Content -LiteralPath $stdout -Raw) + [string](Get-Content -LiteralPath $stderr -Raw)
        if ($startupLog -match 'Initializations complete') { return }
        Start-Sleep -Milliseconds 100
    }
    throw "Probe driver did not initialize; see $stdout and $stderr"
}
function Request-Probe([string]$phase, [string]$target = '/clone/migration_save_probe.lpc') {
    [IO.File]::WriteAllText((Join-Path $suite 'data/migration_phase'), $phase)
    $raw = & $ClientPath --reload-loaded $configPath $target
    $response = ($raw -join "`n") | ConvertFrom-Json
    $response | ConvertTo-Json -Depth 30 | Set-Content -LiteralPath (Join-Path $OutputDir ('response-' + $script:probeNumber + '-' + $phase + '.json'))
    return $response
}
function Require-Success($response) {
    if (!$response.ok -or @($response.diagnostics).Count -ne 0 -or @($response.runtime_errors).Count -ne 0) {
        throw ('Compile service failed: ' + ($response | ConvertTo-Json -Depth 20 -Compress))
    }
}
function Require-Result($response, [string]$pattern) {
    Require-Success $response
    $result = [IO.File]::ReadAllText((Join-Path $suite 'data/migration_result'))
    if ($result -notmatch $pattern) { throw "Missing result matching $pattern" }
}

try {
    Start-Probe $LegacyDriverPath
    Require-Result (Request-Probe '1') '^SAVE_RESULT:[1-9][0-9]*'
    Stop-Probe
    Start-Probe $DriverPath
    Require-Result (Request-Probe 'restore') '^RESTORE_RESULT:1:1:.*存档兼容'
    $savePath = Join-Path $suite 'data/migration_save_probe.o'
    $before = [Convert]::ToBase64String([IO.File]::ReadAllBytes($savePath))
    $held = [IO.File]::Open($savePath, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try {
        Require-Result (Request-Probe '2') '^SAVE_RESULT:0'
        if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($savePath)) -ne $before) { throw 'Locked save changed on disk' }
    } finally {
        $held.Dispose()
    }
    Require-Result (Request-Probe '3') '^SAVE_RESULT:[1-9][0-9]*'
    if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($savePath)) -eq $before) { throw 'Save did not update after releasing the handle' }
    $bad = Request-Probe 'bad-syntax' '/clone/migration_bad_syntax.lpc'
    if ($bad.ok -or @($bad.diagnostics).Count -eq 0) { throw 'Missing syntax diagnostics' }
    Stop-Probe
    Start-Probe $LegacyDriverPath
    Require-Result (Request-Probe 'restore') '^RESTORE_RESULT:1:3:.*存档兼容'
    $summary = [ordered]@{OldToNew=$true; LockedSaveReturnsZero=$true; LockedFileUnchanged=$true; SaveAfterUnlock=$true; NewToOld=$true; SyntaxDiagnostics=$true; Suite=$suite}
    $summary | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDir 'summary.json')
    $summary | ConvertTo-Json -Compress
} finally {
    Stop-Probe
}
