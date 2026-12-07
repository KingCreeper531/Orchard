# Builds dist\Orchard-Setup-<version>.exe from this checkout's programs (.\build.ps1) and the
# runtime parts of an installed Orchard, without building QEMU, reims-ctl or the GPU files.
#
#   .\packaging\build-installer.ps1                      runtime parts from %LOCALAPPDATA%\Programs\Orchard
#   .\packaging\build-installer.ps1 -FromInstall D:\Orchard  ... from another installation
#
# Needs Inno Setup 6 (winget install JRSoftware.InnoSetup). The installer has Orchard's AppId, so it
# installs over (upgrades) an existing Orchard, keeping macOS, apps and settings.
param(
    [string]$FromInstall = $(if (Test-Path (Join-Path $env:LOCALAPPDATA 'Programs\Orchard')) { Join-Path $env:LOCALAPPDATA 'Programs\Orchard' }
        else { Join-Path $env:LOCALAPPDATA 'Programs\WSM' }),   # its folder before the rename
    [string]$BinDir = "",
    [string]$MesaDir = "",
    [string]$Iscc = ""
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

if (-not $Iscc) {
    $Iscc = @((Get-Command iscc -ErrorAction SilentlyContinue).Source,
              (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'),
              (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe'),
              (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')) |
        Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if (-not $Iscc) { throw 'Inno Setup 6 not found. Install it (winget install JRSoftware.InnoSetup) or pass -Iscc.' }
}

$hpp = Get-Content -Raw (Join-Path $root 'src\orchard-runtime\include\orchard\version.hpp')
if ($hpp -notmatch 'kOrchardVersion\s*=\s*"([^"]+)"') { throw 'kOrchardVersion not found in version.hpp' }
$version = $Matches[1]
# File version fields take digits only: 0.2.7-dev -> 0.2.7.0
$numbers = @(($version -split '[-+]')[0] -split '\.' | ForEach-Object { [int]$_ })
while ($numbers.Count -lt 4) { $numbers += 0 }
$fileVersion = ($numbers[0..3] -join '.')

$releaseArgs = @{ Version = $version; NoZip = $true; FromInstall = $FromInstall }
if ($BinDir) { $releaseArgs.BinDir = $BinDir }
if ($MesaDir) { $releaseArgs.MesaDir = $MesaDir }
& (Join-Path $PSScriptRoot 'build-release.ps1') @releaseArgs
$stage = Join-Path $root "dist\Orchard-$version-win64"

& $Iscc "/DStageDir=$stage" "/DMyAppVersion=$version" "/DMyFileVersion=$fileVersion" (Join-Path $PSScriptRoot 'orchard-setup.iss')
if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed ($LASTEXITCODE)" }
$exe = Join-Path $root "dist\Orchard-Setup-$version.exe"
$hash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  Orchard-Setup-$version.exe" | Set-Content -LiteralPath "$exe.sha256" -Encoding ascii
Write-Host ("==> {0} ({1:N0} MB)`n    SHA-256 {2}" -f $exe, ((Get-Item $exe).Length / 1MB), $hash)
