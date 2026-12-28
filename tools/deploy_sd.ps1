<#
.SYNOPSIS
    Safe deployment helper for drakengard-nx (.nro + settings + assets) to Switch SD or nxlink.
.DESCRIPTION
    Copies only the compiled drakengard_nx.nro, optional settings.txt (if not
    present or -OverwriteSettings), and updated port assets to a Switch SD card
    folder, OR pushes directly over Wi-Fi via nxlink.
    HARD GUARDRAIL: Never deletes, modifies, or overwrites anything under gamedata/.
#>
param(
    [string]$SdDest = '',
    [string]$NxLinkIp = '',
    [string]$NroPath = '',
    [string]$Config = 'Release',
    [switch]$OverwriteSettings,
    [switch]$NxLinkServer,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

if (-not $NroPath) {
    $NroPath = Join-Path $root ("build\nx-" + $Config.ToLower() + "\drakengard_nx.nro")
}
if (-not (Test-Path -LiteralPath $NroPath)) {
    throw "NRO not found at '$NroPath'. Run tools/build_nx.ps1 first."
}

if (-not $SdDest -and -not $NxLinkIp) {
    Write-Host "Usage:"
    Write-Host "  SD deploy     : .\tools\deploy_sd.ps1 -SdDest 'E:\switch\drakengard-nx' [-DryRun]"
    Write-Host "  nxlink deploy : .\tools\deploy_sd.ps1 -NxLinkIp '192.168.1.50' [-NxLinkServer] [-DryRun]"
    exit 1
}

# 1. nxlink Wi-Fi push
if ($NxLinkIp) {
    $nxlink = $null
    foreach ($cand in @(
        (Join-Path $env:DEVKITPRO 'tools\bin\nxlink.exe'),
        'C:\msys64\opt\devkitpro\tools\bin\nxlink.exe',
        'C:\devkitPro\tools\bin\nxlink.exe'
    )) {
        if ($cand -and (Test-Path -LiteralPath $cand)) { $nxlink = $cand; break }
    }
    if (-not $nxlink) {
        $cmd = Get-Command nxlink -ErrorAction SilentlyContinue
        if ($cmd) { $nxlink = $cmd.Source }
    }
    if (-not $nxlink) {
        throw "nxlink.exe not found. Ensure devkitPro switch-tools is installed."
    }

    $nxArgs = @('-a', $NxLinkIp)
    if ($NxLinkServer) { $nxArgs += '-s' }
    $nxArgs += $NroPath

    Write-Host "nxlink command: `"$nxlink`" $($nxArgs -join ' ')"
    if ($DryRun) {
        Write-Host "[DryRun] Skipping nxlink execution."
        exit 0
    }
    & $nxlink @nxArgs
    exit $LASTEXITCODE
}

# 2. SD Card deployment (strictly protecting gamedata/)
if ($SdDest) {
    $normDest = [System.IO.Path]::GetFullPath($SdDest)
    if ($normDest -match '(?i)\\gamedata(\\|$)') {
        throw "SAFETY GUARDRAIL: Refusing to target gamedata/ directory ($normDest)."
    }

    Write-Host "Deploying drakengard-nx to SD path: $normDest"
    if (-not $DryRun) {
        New-Item -ItemType Directory -Force -Path $normDest | Out-Null
    }

    # Copy NRO
    $dstNro = Join-Path $normDest 'drakengard_nx.nro'
    Write-Host ("  [COPY] {0} -> {1}" -f $NroPath, $dstNro)
    if (-not $DryRun) {
        Copy-Item -LiteralPath $NroPath -Destination $dstNro -Force
    }

    # Copy settings.txt only if present in repo assets/ and safe to write
    $srcSettings = Join-Path $root 'assets\settings.txt'
    $dstSettings = Join-Path $normDest 'settings.txt'
    if (Test-Path -LiteralPath $srcSettings) {
        if ($OverwriteSettings -or -not (Test-Path -LiteralPath $dstSettings)) {
            Write-Host ("  [COPY] {0} -> {1}" -f $srcSettings, $dstSettings)
            if (-not $DryRun) {
                Copy-Item -LiteralPath $srcSettings -Destination $dstSettings -Force
            }
        } else {
            Write-Host ("  [SKIP] {0} already exists (pass -OverwriteSettings to replace)" -f $dstSettings)
        }
    }

    # Copy port assets if assets/ exists, NEVER touching gamedata/
    $srcAssets = Join-Path $root 'assets'
    if (Test-Path -LiteralPath $srcAssets) {
        $items = Get-ChildItem -Recurse -File -LiteralPath $srcAssets | Where-Object {
            $_.Name -ne 'settings.txt' -and ($_.FullName -notmatch '(?i)\\gamedata\\')
        }
        foreach ($item in $items) {
            $rel = $item.FullName.Substring($srcAssets.Length).TrimStart('\', '/')
            if ($rel -match '(?i)^gamedata[\\/]') { continue }
            $dstFile = Join-Path $normDest (Join-Path 'assets' $rel)
            Write-Host ("  [COPY] assets\{0} -> {1}" -f $rel, $dstFile)
            if (-not $DryRun) {
                New-Item -ItemType Directory -Force -Path (Split-Path $dstFile) | Out-Null
                Copy-Item -LiteralPath $item.FullName -Destination $dstFile -Force
            }
        }
    }

    Write-Host "Deployment complete. User saves in '$normDest\gamedata\' were never touched."
}
