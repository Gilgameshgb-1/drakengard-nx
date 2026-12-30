<#
.SYNOPSIS
    Deterministic, non-interactive Nintendo Switch (.nro) build runner.
.DESCRIPTION
    Configures and builds the Switch .nro target via CMake + Ninja + devkitA64.
    Captures full stdout/stderr to logs/build_nx.log, writes status JSON to
    logs/build_nx_status.json, and prints a concise high-signal summary.
#>
param(
    [ValidateSet('Release', 'Debug')][string]$Config = 'Release',
    [ValidateRange(1, 64)][int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount),
    [string]$Target = 'drakengard_nx_nro',
    [string]$DevkitPro = '',
    [switch]$Clean,
    [switch]$Reconfigure,
    [switch]$ConfigureOnly,
    [string]$Order = ''   # a linker script of tools/order_functions.py (DRK_ORDER); empty: libnx's own
)

$ErrorActionPreference = 'Continue'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$logsDir = Join-Path $root 'logs'
New-Item -ItemType Directory -Force -Path $logsDir | Out-Null

$logFile    = Join-Path $logsDir 'build_nx.log'
$statusFile = Join-Path $logsDir 'build_nx_status.json'
$buildDir   = Join-Path $root ("build\nx-" + $Config.ToLower())

# Auto-detect DEVKITPRO
if (-not $DevkitPro) {
    foreach ($cand in @($env:DEVKITPRO, 'C:\msys64\opt\devkitpro', 'C:\devkitPro', 'D:\devkitPro')) {
        if ($cand -and (Test-Path -LiteralPath (Join-Path $cand 'libnx\switch.specs'))) {
            $DevkitPro = $cand
            break
        }
    }
}

$sw = [System.Diagnostics.Stopwatch]::StartNew()
$state = [ordered]@{
    target       = $Target
    config       = $Config
    devkitpro    = $DevkitPro
    build_dir    = $buildDir
    started_utc  = [DateTime]::UtcNow.ToString('o')
    phase        = 'init'
    exit_code    = -1
    nro_path     = $null
    nro_bytes    = 0
    nro_magic_ok = $false
}

function Save-Status {
    $state.elapsed_sec = [Math]::Round($sw.Elapsed.TotalSeconds, 2)
    $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statusFile -Encoding utf8
}

if (-not $DevkitPro) {
    $msg = "ERROR: Could not find devkitPro Switch installation (libnx/switch.specs). Run tools/check_env.ps1."
    Set-Content -LiteralPath $logFile -Value $msg -Encoding utf8
    $state.phase = 'failed'
    $state.exit_code = 2
    $state.error = $msg
    Save-Status
    Write-Host $msg
    exit 2
}

$dkpCmake = $DevkitPro -replace '\\', '/'
$ninjaCmd = Get-Command ninja -ErrorAction SilentlyContinue
if (-not $ninjaCmd) {
    $msg = "ERROR: ninja not found on PATH."
    Set-Content -LiteralPath $logFile -Value $msg -Encoding utf8
    $state.phase = 'failed'
    $state.exit_code = 2
    $state.error = $msg
    Save-Status
    Write-Host $msg
    exit 2
}

if ($Clean -and (Test-Path -LiteralPath $buildDir)) {
    Remove-Item -Recurse -Force -LiteralPath $buildDir
}

# Set DEVKITPRO in child process env for tools that inspect it
$env:DEVKITPRO = $dkpCmake

$logLines = New-Object System.Collections.Generic.List[string]
$logLines.Add("=== drakengard-nx Switch Build ($Config) ===")
$logLines.Add("Timestamp : $([DateTime]::UtcNow.ToString('o'))")
$logLines.Add("DEVKITPRO : $dkpCmake")
$logLines.Add("Build Dir : $buildDir")
$logLines.Add("")

# Phase 1: Configure
$state.phase = 'configure'
Save-Status

$cfgArgs = @(
    '-S', $root,
    '-B', $buildDir,
    '-G', 'Ninja',
    "-DCMAKE_BUILD_TYPE=$Config",
    "-DCMAKE_TOOLCHAIN_FILE=$root\cmake\switch-devkitA64.cmake",
    "-DDEVKITPRO=$dkpCmake",
    "-DCMAKE_MAKE_PROGRAM=$($ninjaCmd.Source)",
    "-DDRK_ORDER=$Order"
)
if ($Reconfigure) { $cfgArgs += '--fresh' }

$logLines.Add("--- [CONFIGURE] cmake $($cfgArgs -join ' ') ---")
$cfgOut = & cmake @cfgArgs 2>&1
$cfgExit = $LASTEXITCODE
foreach ($l in $cfgOut) { $logLines.Add("$l") }

$finalExit = $cfgExit
if ($cfgExit -eq 0 -and -not $ConfigureOnly) {
    # Phase 2: Build
    $state.phase = 'build'
    Save-Status

    $bldArgs = @('--build', $buildDir, '--target', $Target, '-j', "$Jobs")
    $logLines.Add("")
    $logLines.Add("--- [BUILD] cmake $($bldArgs -join ' ') ---")
    $bldOut = & cmake @bldArgs 2>&1
    $finalExit = $LASTEXITCODE
    foreach ($l in $bldOut) { $logLines.Add("$l") }
}

# Write full log
$logLines | Set-Content -LiteralPath $logFile -Encoding utf8

# Validate .nro artifact
$nroPath = Join-Path $buildDir 'drakengard_nx.nro'
if ($finalExit -eq 0 -and -not $ConfigureOnly -and (Test-Path -LiteralPath $nroPath)) {
    $fi = Get-Item -LiteralPath $nroPath
    $state.nro_path = $nroPath
    $state.nro_bytes = $fi.Length
    # Verify NRO0 magic at offset 0x10
    $fs = [System.IO.File]::OpenRead($nroPath)
    try {
        $buf = New-Object byte[] 20
        $read = $fs.Read($buf, 0, 20)
        if ($read -ge 20) {
            $magic = [System.Text.Encoding]::ASCII.GetString($buf, 16, 4)
            $state.nro_magic_ok = ($magic -eq 'NRO0')
        }
    } finally {
        $fs.Dispose()
    }
}

$state.phase = if ($finalExit -eq 0) { 'complete' } else { 'failed' }
$state.exit_code = $finalExit
$state.finished_utc = [DateTime]::UtcNow.ToString('o')
Save-Status

# High-signal summary to stdout
Write-Host "=== build_nx ($Config) Summary ==="
Write-Host ("Exit Code : {0}  (elapsed: {1:N2}s)" -f $finalExit, $sw.Elapsed.TotalSeconds)
Write-Host ("Full Log  : {0}" -f $logFile)

if ($finalExit -eq 0) {
    if ($state.nro_path) {
        Write-Host ("NRO Output: {0}" -f $state.nro_path)
        Write-Host ("NRO Size  : {0:N0} bytes ({1:N2} KiB) | NRO0 magic: {2}" -f $state.nro_bytes, ($state.nro_bytes / 1024.0), $(if ($state.nro_magic_ok) { 'VALID' } else { 'INVALID' }))
    } elseif ($ConfigureOnly) {
        Write-Host "Configure succeeded (-ConfigureOnly)."
    }
} else {
    Write-Host "First 30 error/diagnostic lines:"
    $errLines = $logLines | Where-Object { $_ -match '(?i)(error:|fatal error:|CMake Error|undefined reference|FAILED:|ld\.exe:|collect2:)' } | Select-Object -First 30
    if (-not $errLines) {
        $errLines = $logLines | Select-Object -Last 30
    }
    foreach ($el in $errLines) {
        Write-Host ("  " + $el)
    }
}

exit $finalExit
