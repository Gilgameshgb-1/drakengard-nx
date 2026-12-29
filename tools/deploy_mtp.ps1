<#
.SYNOPSIS
    Deploys drakengard_nx.nro (and optionally settings.txt or shaders.pak) to a connected
    Nintendo Switch over USB MTP (never touches gamedata/ or game/).
.DESCRIPTION
    Uses Windows PowerShell 5.1 WinRT StorageDevice APIs to delete old files and readback-verify
    SHA-256 hashes, and Shell.Application CopyHere (held alive until transfer completes) to write.
#>
param(
    [string]$NroPath      = "D:\drakengard-nx\build\nx-release\drakengard_nx.nro",
    [string]$SettingsPath = "",
    [string]$ShadersPak   = "",
    [string[]]$MovieFiles = @(),
    [switch]$SkipVerify
)

$ErrorActionPreference = 'Stop'

if ($PSVersionTable.PSVersion.Major -ge 6) {
    # Re-launch under Windows PowerShell 5.1 for WinRT + Shell COM interop
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $MyInvocation.MyCommand.Path, '-NroPath', $NroPath)
    if ($SettingsPath) { $argList += @('-SettingsPath', $SettingsPath) }
    if ($ShadersPak)   { $argList += @('-ShadersPak', $ShadersPak) }
    if ($MovieFiles.Count -gt 0) { $argList += @('-MovieFiles', ($MovieFiles -join ',')) }
    if ($SkipVerify)   { $argList += '-SkipVerify' }
    & powershell.exe @argList
    exit $LASTEXITCODE
}

Add-Type -AssemblyName System.Runtime.WindowsRuntime
foreach ($t in @(
    [Windows.Devices.Enumeration.DeviceInformation,Windows.Devices.Enumeration,ContentType=WindowsRuntime],
    [Windows.Devices.Portable.StorageDevice,Windows.Devices.Portable,ContentType=WindowsRuntime],
    [Windows.Storage.StorageFolder,Windows.Storage,ContentType=WindowsRuntime],
    [Windows.Storage.StorageFile,Windows.Storage,ContentType=WindowsRuntime],
    [Windows.Storage.FileProperties.BasicProperties,Windows.Storage,ContentType=WindowsRuntime],
    [Windows.Storage.Streams.IRandomAccessStream,Windows.Storage.Streams,ContentType=WindowsRuntime],
    [Windows.Devices.Enumeration.DeviceInformationCollection,Windows.Devices.Enumeration,ContentType=WindowsRuntime]
)) { $t | Out-Null }

$asTaskGeneric = [System.WindowsRuntimeSystemExtensions].GetMethods() |
    Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' } |
    Select-Object -First 1
$asTaskAction = [System.WindowsRuntimeSystemExtensions].GetMethods() |
    Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' } |
    Select-Object -First 1

function Await($op, [Type]$resType) {
    $t = $asTaskGeneric.MakeGenericMethod($resType).Invoke($null, @($op))
    $t.Wait(-1) | Out-Null
    return $t.Result
}
function AwaitAction($op) {
    $t = $asTaskAction.Invoke($null, @($op))
    $t.Wait(-1) | Out-Null
}

function Get-WinRtFolder([string[]]$SubPath) {
    $devices = Await ([Windows.Devices.Enumeration.DeviceInformation]::FindAllAsync([Windows.Devices.Enumeration.DeviceClass]::PortableStorageDevice)) ([Windows.Devices.Enumeration.DeviceInformationCollection])
    $dev = $devices | Where-Object { $_.Name -eq 'Nintendo Switch' } | Select-Object -First 1
    if (-not $dev) { throw "Nintendo Switch MTP device not found. Connect Switch via USB (DBI/Hekate/Atmosphere MTP)." }
    $folder = [Windows.Devices.Portable.StorageDevice]::FromId($dev.Id)
    foreach ($sub in $SubPath) {
        $folder = Await ($folder.GetFolderAsync($sub)) ([Windows.Storage.StorageFolder])
    }
    return $folder
}

function Get-ShellFolder([string[]]$SubPath) {
    $shell = New-Object -ComObject Shell.Application
    $dev = $shell.NameSpace(17).Items() | Where-Object { $_.Name -eq 'Nintendo Switch' } | Select-Object -First 1
    if (-not $dev) { throw "Nintendo Switch Shell MTP device not found." }
    $f = $dev.GetFolder
    foreach ($sub in $SubPath) {
        $it = $f.Items() | Where-Object { $_.Name -eq $sub } | Select-Object -First 1
        if (-not $it) { throw "MTP folder '$sub' not found under $($SubPath -join '/')" }
        $f = $it.GetFolder
    }
    return $f
}

function Push-MtpFile([string]$LocalFile, [string[]]$RemoteDir, [bool]$Verify) {
    if (-not (Test-Path $LocalFile)) { throw "Local file not found: $LocalFile" }
    $fi = Get-Item $LocalFile
    $wantSize = [int64]$fi.Length
    $wantHash = (Get-FileHash $fi.FullName -Algorithm SHA256).Hash
    $name = $fi.Name

    Write-Host "[mtp] Deploying $name ($wantSize bytes, sha256=$($wantHash.Substring(0,16))...) -> $($RemoteDir -join '/')"

    # Delete existing file first so Shell CopyHere never prompts or creates a duplicate "(1)"
    try {
        $wrDir = Get-WinRtFolder $RemoteDir
        $old = Await ($wrDir.GetFileAsync($name)) ([Windows.Storage.StorageFile])
        AwaitAction ($old.DeleteAsync())
        Write-Host "[mtp] Removed previous remote $name"
    } catch {
        # Not present yet
    }

    # Copy via Shell COM (0x14 = FOF_NOCONFIRMATION | FOF_SILENT)
    $shDir = Get-ShellFolder $RemoteDir
    $shDir.CopyHere($fi.FullName, 0x14)

    # Wait until remote file reaches exact expected size and settles
    $reached = $false
    for ($i = 0; $i -lt 120; $i++) {
        Start-Sleep -Seconds 2
        try {
            $wrDir = Get-WinRtFolder $RemoteDir
            $rf = Await ($wrDir.GetFileAsync($name)) ([Windows.Storage.StorageFile])
            $bp = Await ($rf.GetBasicPropertiesAsync()) ([Windows.Storage.FileProperties.BasicProperties])
            if ([int64]$bp.Size -eq $wantSize) {
                $reached = $true
                break
            }
        } catch {}
    }
    if (-not $reached) { throw "MTP copy timed out before reaching $wantSize bytes for $name" }
    Start-Sleep -Seconds 2

    if ($Verify) {
        $tmpDir = "D:\drakengard-nx\out\sd_pull"
        if (-not (Test-Path $tmpDir)) { New-Item -ItemType Directory -Path $tmpDir -Force | Out-Null }
        $rbPath = Join-Path $tmpDir ("readback_" + $name)
        $wrDir = Get-WinRtFolder $RemoteDir
        $rf = Await ($wrDir.GetFileAsync($name)) ([Windows.Storage.StorageFile])
        $stream = Await ($rf.OpenAsync([Windows.Storage.FileAccessMode]::Read)) ([Windows.Storage.Streams.IRandomAccessStream])
        $inStream = [System.IO.WindowsRuntimeStreamExtensions]::AsStreamForRead($stream)
        $outStream = [System.IO.File]::Create($rbPath)
        $inStream.CopyTo($outStream)
        $outStream.Dispose(); $inStream.Dispose(); $stream.Dispose()
        $gotHash = (Get-FileHash $rbPath -Algorithm SHA256).Hash
        if ($gotHash -ne $wantHash) {
            throw "SHA-256 MISMATCH for $name! expected=$wantHash got=$gotHash"
        }
        Write-Host "[mtp] VERIFIED $name ($wantSize B, sha256=$gotHash)"
    } else {
        Write-Host "[mtp] Copied $name ($wantSize B, verify skipped)"
    }
}

$appDir = @('SD Card', 'switch', 'drakengard-nx')
if ($NroPath -and (Test-Path $NroPath)) {
    Push-MtpFile -LocalFile $NroPath -RemoteDir $appDir -Verify (-not $SkipVerify)
}
if ($SettingsPath) {
    Push-MtpFile -LocalFile $SettingsPath -RemoteDir $appDir -Verify (-not $SkipVerify)
}
if ($ShadersPak) {
    Push-MtpFile -LocalFile $ShadersPak -RemoteDir ($appDir + @('shader_cache', 'dk')) -Verify (-not $SkipVerify)
}
if ($MovieFiles.Count -gt 0) {
    $moviesDir = $appDir + @('game', 'PS3_GAME', 'USRDIR', 'SQEX03GAME', 'MOVIES')
    foreach ($entry in $MovieFiles) {
        foreach ($mf in ($entry -split ',')) {
            $mf = $mf.Trim()
            if ($mf) {
                Push-MtpFile -LocalFile $mf -RemoteDir $moviesDir -Verify $false
            }
        }
    }
}
Write-Host "[mtp] Done."
