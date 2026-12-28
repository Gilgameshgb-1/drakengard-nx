<#
.SYNOPSIS
    Fast host-PC validation build runner for drakengard-nx.
.DESCRIPTION
    Configures and builds the native host PC validation target via CMake + Ninja,
    captures full output to logs/build_pc.log, prints a concise summary, and
    optionally runs the resulting validation binary.
#>
param(
    [ValidateSet('Release', 'Debug')][string]$Config = 'Release',
    [ValidateRange(1, 64)][int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount),
    [switch]$Clean,
    [switch]$NoRun
)

$ErrorActionPreference = 'Continue'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$logsDir = Join-Path $root 'logs'
New-Item -ItemType Directory -Force -Path $logsDir | Out-Null

$logFile  = Join-Path $logsDir 'build_pc.log'
$buildDir = Join-Path $root ("build\pc-" + $Config.ToLower())

if ($Clean -and (Test-Path -LiteralPath $buildDir)) {
    Remove-Item -Recurse -Force -LiteralPath $buildDir
}

# Ensure a host C++ compiler is discoverable (MinGW64 fallback if not on PATH)
$extraCmakeArgs = @()
if (-not (Get-Command g++ -ErrorAction SilentlyContinue) -and -not (Get-Command clang++ -ErrorAction SilentlyContinue) -and -not (Get-Command cl -ErrorAction SilentlyContinue)) {
    if (Test-Path 'C:\mingw64\bin\g++.exe') {
        $env:PATH = "C:\mingw64\bin;$env:PATH"
        $extraCmakeArgs += @('-DCMAKE_C_COMPILER=C:/mingw64/bin/gcc.exe', '-DCMAKE_CXX_COMPILER=C:/mingw64/bin/g++.exe')
    }
}

$sw = [System.Diagnostics.Stopwatch]::StartNew()
$logLines = New-Object System.Collections.Generic.List[string]
$logLines.Add("=== drakengard-nx Host PC Validation Build ($Config) ===")
$logLines.Add("Timestamp : $([DateTime]::UtcNow.ToString('o'))")
$logLines.Add("Build Dir : $buildDir")
$logLines.Add("")

$cfgArgs = @('-S', $root, '-B', $buildDir, '-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$Config") + $extraCmakeArgs
$logLines.Add("--- [CONFIGURE] cmake $($cfgArgs -join ' ') ---")
$cfgOut = & cmake @cfgArgs 2>&1
$exitCode = $LASTEXITCODE
foreach ($l in $cfgOut) { $logLines.Add("$l") }

if ($exitCode -eq 0) {
    $logLines.Add("")
    $logLines.Add("--- [BUILD] cmake --build $buildDir -j $Jobs ---")
    $bldOut = & cmake --build $buildDir -j $Jobs 2>&1
    $exitCode = $LASTEXITCODE
    foreach ($l in $bldOut) { $logLines.Add("$l") }
}

$exePath = Join-Path $buildDir 'drakengard_pc_validate.exe'
$runOut = @()
if ($exitCode -eq 0 -and -not $NoRun -and (Test-Path -LiteralPath $exePath)) {
    $logLines.Add("")
    $logLines.Add("--- [RUN] $exePath ---")
    $runOut = & $exePath 2>&1
    $exitCode = $LASTEXITCODE
    foreach ($l in $runOut) { $logLines.Add("$l") }
}

$logLines | Set-Content -LiteralPath $logFile -Encoding utf8

Write-Host "=== build_pc ($Config) Summary ==="
Write-Host ("Exit Code : {0}  (elapsed: {1:N2}s)" -f $exitCode, $sw.Elapsed.TotalSeconds)
Write-Host ("Full Log  : {0}" -f $logFile)
if ($exitCode -eq 0) {
    if (Test-Path -LiteralPath $exePath) {
        $fi = Get-Item -LiteralPath $exePath
        Write-Host ("Binary    : {0} ({1:N0} bytes)" -f $exePath, $fi.Length)
    }
    if ($runOut) {
        Write-Host ("Run Output: {0}" -f ($runOut -join ' | '))
    }
} else {
    Write-Host "First 30 error lines:"
    $errLines = $logLines | Where-Object { $_ -match '(?i)(error:|fatal error:|CMake Error|undefined reference|FAILED:)' } | Select-Object -First 30
    if (-not $errLines) { $errLines = $logLines | Select-Object -Last 30 }
    foreach ($el in $errLines) { Write-Host ("  " + $el) }
}

exit $exitCode
