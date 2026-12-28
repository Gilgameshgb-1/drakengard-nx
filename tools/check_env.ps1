<#
.SYNOPSIS
    Environment & Toolchain Audit for drakengard-nx (Nintendo Switch + Host PC).
.DESCRIPTION
    Inspects devkitPro (native Windows MSYS2 / C:\devkitPro / WSL2), host PC
    compilers & build tools, optional Switch emulators / deployment utilities,
    and game_files/ readiness. Outputs concise text or -Json.
#>
param(
    [switch]$Json,
    [switch]$SkipWsl,
    [switch]$SkipGameFiles
)

$ErrorActionPreference = 'Continue'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

function Get-CmdInfo([string[]]$Names) {
    foreach ($n in $Names) {
        $c = Get-Command $n -ErrorAction SilentlyContinue
        if ($c) { return $c.Source }
    }
    return $null
}

function Get-FirstLine([string]$Exe, [string[]]$CmdArgs) {
    if (-not $Exe) { return $null }
    try {
        $out = & $Exe @CmdArgs 2>&1 | Select-Object -First 1
        return "$out".Trim()
    } catch {
        return $null
    }
}

# ---------------------------------------------------------------------------
# 1. Switch Toolchain Audit (Windows devkitPro candidates)
# ---------------------------------------------------------------------------
$dkpCandidates = @()
if ($env:DEVKITPRO) { $dkpCandidates += $env:DEVKITPRO }
$dkpCandidates += @('C:\msys64\opt\devkitpro', 'C:\devkitPro', 'D:\devkitPro')
$dkpCandidates = $dkpCandidates | Select-Object -Unique

$dkpProbes = @()
$bestWinDkp = $null
foreach ($cand in $dkpCandidates) {
    if (-not (Test-Path -LiteralPath $cand)) { continue }
    $gccPath      = Join-Path $cand 'devkitA64\bin\aarch64-none-elf-gcc.exe'
    $gxxPath      = Join-Path $cand 'devkitA64\bin\aarch64-none-elf-g++.exe'
    $libnxHdr     = Join-Path $cand 'libnx\include\switch.h'
    $libnxLib     = Join-Path $cand 'libnx\lib\libnx.a'
    $libnxSpecs   = Join-Path $cand 'libnx\switch.specs'
    $dekoHdr      = Join-Path $cand 'libnx\include\deko3d.h'
    $dekoLib      = Join-Path $cand 'libnx\lib\libdeko3d.a'
    $uamPath      = Join-Path $cand 'tools\bin\uam.exe'
    $nacptoolPath = Join-Path $cand 'tools\bin\nacptool.exe'
    $elf2nroPath  = Join-Path $cand 'tools\bin\elf2nro.exe'
    $nxlinkPath   = Join-Path $cand 'tools\bin\nxlink.exe'
    $portlibsDir  = Join-Path $cand 'portlibs\switch\lib'
    $zlibLib      = Join-Path $portlibsDir 'libz.a'
    $zstdLib      = Join-Path $portlibsDir 'libzstd.a'

    $hasSwitch = (Test-Path $gccPath) -and (Test-Path $libnxHdr) -and (Test-Path $dekoLib) -and (Test-Path $elf2nroPath) -and (Test-Path $nacptoolPath)
    $probe = [ordered]@{
        path           = $cand
        ready          = $hasSwitch
        devkitA64      = (Test-Path $gccPath) -and (Test-Path $gxxPath)
        gcc_version    = if (Test-Path $gccPath) { Get-FirstLine $gccPath @('--version') } else { $null }
        libnx          = (Test-Path $libnxHdr) -and (Test-Path $libnxLib) -and (Test-Path $libnxSpecs)
        deko3d         = (Test-Path $dekoHdr) -and (Test-Path $dekoLib)
        uam            = Test-Path $uamPath
        nacptool       = Test-Path $nacptoolPath
        elf2nro        = Test-Path $elf2nroPath
        nxlink         = Test-Path $nxlinkPath
        portlibs_zlib  = Test-Path $zlibLib
        portlibs_zstd  = Test-Path $zstdLib
    }
    $dkpProbes += $probe
    if ($hasSwitch -and -not $bestWinDkp) {
        $bestWinDkp = $probe
    }
}

# ---------------------------------------------------------------------------
# 2. WSL2 devkitPro Probe (read-only, bounded timeout so it never hangs)
# ---------------------------------------------------------------------------
function Invoke-WithTimeout([string]$FileName, [string]$Arguments, [int]$TimeoutMs = 5000) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $FileName
    $psi.Arguments = $Arguments
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.EnvironmentVariables['WSL_UTF8'] = '1'
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    [void]$p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit($TimeoutMs)) {
        try { $p.Kill() } catch {}
        return [ordered]@{ timed_out = $true; exit_code = -1; stdout = ''; stderr = "Timed out after ${TimeoutMs}ms" }
    }
    return [ordered]@{ timed_out = $false; exit_code = $p.ExitCode; stdout = $outTask.Result; stderr = $errTask.Result }
}

$wslInfo = [ordered]@{ available = $false; distros = @() }
$wslExe = Get-CmdInfo @('wsl')
if (-not $SkipWsl -and $wslExe) {
    $wslInfo.available = $true
    $listRes = Invoke-WithTimeout $wslExe '-l -q' 5000
    if (-not $listRes.timed_out) {
        $rawDistros = ($listRes.stdout -replace "`0", '') -split "`r?`n" | ForEach-Object { ($_ -replace '[^\x20-\x7E]', '').Trim() } | Where-Object { $_ -ne '' }
        foreach ($d in $rawDistros) {
            $probeRes = Invoke-WithTimeout $wslExe "-d $d -- bash -lc `"echo OK; [ -d /opt/devkitpro ] && echo DKP=1 || echo DKP=0; [ -x /opt/devkitpro/devkitA64/bin/aarch64-none-elf-gcc ] && echo A64=1 || echo A64=0; [ -f /opt/devkitpro/libnx/lib/libdeko3d.a ] && echo DEKO=1 || echo DEKO=0; [ -x /opt/devkitpro/tools/bin/uam ] && echo UAM=1 || echo UAM=0`"" 8000
            $joined = (($probeRes.stdout + "`n" + $probeRes.stderr) -replace "`0", '')
            if (-not $probeRes.timed_out -and ($joined -match '(?m)^OK\r?$')) {
                $wslInfo.distros += [ordered]@{
                    name       = $d
                    reachable  = $true
                    devkitpro  = ($joined -match 'DKP=1')
                    devkitA64  = ($joined -match 'A64=1')
                    deko3d     = ($joined -match 'DEKO=1')
                    uam        = ($joined -match 'UAM=1')
                }
            } else {
                $errLine = ($joined.Trim() -split "`r?`n" | Where-Object { $_.Trim() -ne '' } | Select-Object -First 1)
                if (-not $errLine) { $errLine = if ($probeRes.timed_out) { 'Timed out' } else { "Exit $($probeRes.exit_code)" } }
                $wslInfo.distros += [ordered]@{
                    name      = $d
                    reachable = $false
                    error     = $errLine
                }
            }
        }
    }
}

# ---------------------------------------------------------------------------
# 3. Host PC Build Tools
# ---------------------------------------------------------------------------
$cmakeExe  = Get-CmdInfo @('cmake')
$ninjaExe  = Get-CmdInfo @('ninja')
$gitExe    = Get-CmdInfo @('git')
$pythonExe = Get-CmdInfo @('python', 'python3')
$clangExe  = Get-CmdInfo @('clang++', 'clang')
$gxxExe    = Get-CmdInfo @('g++')
if (-not $gxxExe -and (Test-Path 'C:\mingw64\bin\g++.exe')) { $gxxExe = 'C:\mingw64\bin\g++.exe' }
$clExe     = Get-CmdInfo @('cl')
$vcpkgExe  = Get-CmdInfo @('vcpkg')

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$msvcPath = $null
if (Test-Path -LiteralPath $vswhere) {
    $msvcPath = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1)
}

$hostTools = [ordered]@{
    cmake    = [ordered]@{ path = $cmakeExe;  version = Get-FirstLine $cmakeExe  @('--version') }
    ninja    = [ordered]@{ path = $ninjaExe;  version = Get-FirstLine $ninjaExe  @('--version') }
    git      = [ordered]@{ path = $gitExe;    version = Get-FirstLine $gitExe    @('--version') }
    python   = [ordered]@{ path = $pythonExe; version = Get-FirstLine $pythonExe @('--version') }
    gxx      = [ordered]@{ path = $gxxExe;    version = Get-FirstLine $gxxExe    @('--version') }
    clang    = [ordered]@{ path = $clangExe;  version = Get-FirstLine $clangExe  @('--version') }
    msvc     = [ordered]@{ cl = $clExe; vs_path = $msvcPath }
    vcpkg    = [ordered]@{ path = $vcpkgExe }
}

# ---------------------------------------------------------------------------
# 4. Optional Local Testing / Deployment Tools
# ---------------------------------------------------------------------------
$emuMatches = @()
foreach ($emuName in @('Ryujinx', 'Eden', 'yuzu', 'suyu', 'citron')) {
    $cmd = Get-CmdInfo @($emuName, "$emuName.exe")
    if ($cmd) { $emuMatches += $cmd }
}
$nxlinkExe = if ($bestWinDkp -and $bestWinDkp.nxlink) { Join-Path $bestWinDkp.path 'tools\bin\nxlink.exe' } else { Get-CmdInfo @('nxlink') }
$curlExe   = Get-CmdInfo @('curl.exe', 'curl')

$testingTools = [ordered]@{
    emulators = $emuMatches
    nxlink    = $nxlinkExe
    ftp_curl  = $curlExe
}

# ---------------------------------------------------------------------------
# 5. Recommendation & Missing Packages
# ---------------------------------------------------------------------------
$missingSwitch = @()
if (-not $bestWinDkp) {
    $missingSwitch = @('switch-dev (devkitA64, libnx, switch-tools, switch-cmake)', 'deko3d', 'uam', 'switch-zlib', 'switch-libzstd')
    $recommendedPath = 'Install devkitPro Switch packages in MSYS2 (pacman -S switch-dev deko3d uam switch-zlib switch-libzstd) or WSL2 (dkp-pacman -S ...)'
} else {
    if (-not $bestWinDkp.uam)           { $missingSwitch += 'uam' }
    if (-not $bestWinDkp.portlibs_zlib) { $missingSwitch += 'switch-zlib' }
    if (-not $bestWinDkp.portlibs_zstd) { $missingSwitch += 'switch-libzstd' }
    $recommendedPath = "Native Windows CMake + Ninja + cmake/switch-devkitA64.cmake using DEVKITPRO=$($bestWinDkp.path)"
}

$report = [ordered]@{
    workspace        = $root
    switch_ready     = ($null -ne $bestWinDkp)
    recommended_path = $recommendedPath
    missing_switch   = $missingSwitch
    windows_dkp      = $dkpProbes
    wsl              = $wslInfo
    host_tools       = $hostTools
    testing_tools    = $testingTools
}

if ($Json) {
    $report | ConvertTo-Json -Depth 6
    exit $(if ($report.switch_ready) { 0 } else { 1 })
}

Write-Host "================================================================="
Write-Host " drakengard-nx Environment & Toolchain Audit"
Write-Host "================================================================="
Write-Host ""
Write-Host "[1] Switch Toolchain (Windows devkitPro)"
if ($dkpProbes.Count -eq 0) {
    Write-Host "  NOT FOUND in DEVKITPRO / C:\msys64\opt\devkitpro / C:\devkitPro"
} else {
    foreach ($p in $dkpProbes) {
        $tag = if ($p.ready) { "READY" } else { "INCOMPLETE (no Switch devkitA64/libnx/deko3d)" }
        Write-Host ("  - {0}  [{1}]" -f $p.path, $tag)
        if ($p.devkitA64) { Write-Host ("      devkitA64 : OK ({0})" -f $p.gcc_version) }
        if ($p.libnx)     { Write-Host "      libnx     : OK" }
        if ($p.deko3d)    { Write-Host "      deko3d    : OK" }
        if ($p.uam)       { Write-Host "      uam       : OK" }
        if ($p.nacptool -and $p.elf2nro) { Write-Host "      tools     : OK (nacptool, elf2nro$(if($p.nxlink){', nxlink'}))" }
        if ($p.portlibs_zlib -or $p.portlibs_zstd) {
            Write-Host ("      portlibs  : zlib={0}, zstd={1}" -f $p.portlibs_zlib, $p.portlibs_zstd)
        }
    }
}

Write-Host ""
Write-Host "[2] WSL2 devkitPro"
if (-not $wslInfo.available) {
    Write-Host "  WSL not detected or skipped."
} else {
    foreach ($d in $wslInfo.distros) {
        if ($d.reachable) {
            Write-Host ("  - {0}: reachable, /opt/devkitpro={1}, devkitA64={2}, deko3d={3}, uam={4}" -f $d.name, $d.devkitpro, $d.devkitA64, $d.deko3d, $d.uam)
        } else {
            Write-Host ("  - {0}: UNREACHABLE ({1})" -f $d.name, $d.error)
        }
    }
}

Write-Host ""
Write-Host "[3] Host PC Build Tools"
foreach ($k in @('cmake','ninja','git','python','gxx','clang')) {
    $t = $hostTools[$k]
    if ($t.path) {
        Write-Host ("  - {0,-7}: OK  ({1}) -> {2}" -f $k, $t.version, $t.path)
    } else {
        Write-Host ("  - {0,-7}: MISSING" -f $k)
    }
}
Write-Host ("  - msvc   : {0}" -f $(if ($hostTools.msvc.vs_path -or $hostTools.msvc.cl) { "OK ($($hostTools.msvc.vs_path))" } else { "NOT INSTALLED (MinGW g++ available for host validation)" }))
Write-Host ("  - vcpkg  : {0}" -f $(if ($hostTools.vcpkg.path) { "OK ($($hostTools.vcpkg.path))" } else { "NOT INSTALLED" }))

Write-Host ""
Write-Host "[4] Optional Switch Emulators & Hardware Push"
Write-Host ("  - Emulators : {0}" -f $(if ($emuMatches.Count -gt 0) { $emuMatches -join ', ' } else { "None found on PATH (manual hardware push or install Ryujinx/Eden)" }))
Write-Host ("  - nxlink    : {0}" -f $(if ($nxlinkExe) { "OK ($nxlinkExe)" } else { "MISSING" }))
Write-Host ("  - curl/FTP  : {0}" -f $(if ($curlExe) { "OK ($curlExe)" } else { "MISSING" }))

Write-Host ""
Write-Host "[5] Recommended Build Path"
Write-Host ("  => {0}" -f $recommendedPath)
if ($missingSwitch.Count -gt 0) {
    Write-Host ("  Missing Switch packages: {0}" -f ($missingSwitch -join ', '))
}

if (-not $SkipGameFiles -and $pythonExe -and (Test-Path (Join-Path $PSScriptRoot 'verify_game_files.py'))) {
    Write-Host ""
    Write-Host "[6] Game Files Check (tools/verify_game_files.py)"
    & $pythonExe (Join-Path $PSScriptRoot 'verify_game_files.py') --brief
}

exit $(if ($report.switch_ready) { 0 } else { 1 })
