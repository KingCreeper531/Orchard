# Builds Orchard's Windows programs (orchard.exe, orchardd.exe, OrchardManager.exe, orchardlaunch.exe) and tests
# on any Windows PC with Visual Studio 2022 or newer ("Desktop development with C++").
#
#   .\build.ps1            configure + build (Release)
#   .\build.ps1 -Test      ... and run the tests that need no macOS runtime
#
# It finds CMake (on PATH or bundled with Visual Studio), fetches the pinned WebView2 SDK into
# third_party\webview2 when it is missing, and builds out of tree. MSBuild fails on paths longer
# than 260 characters, so when this checkout sits deep in the file system the build folder moves
# to %LOCALAPPDATA%\Orchard-build unless -BuildDir is given.
#
# This builds the Orchard programs only. A full installer also needs QEMU with reims-vgpu, reims-ctl
# and the GPU firmware (scripts\build-reims-vgpu.ps1, then packaging\build-release.ps1 -BinDir).
param(
    [string]$BuildDir = "",
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')][string]$Config = 'Release',
    [switch]$Test,
    [string]$WebView2Version = '1.0.4370.26'
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

# 1. CMake: PATH first, then the copy Visual Studio ships.
$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio was not found. Install Visual Studio 2022 with "Desktop development with C++".' }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Visual Studio has no C++ tools. Add the "Desktop development with C++" workload.' }
    $cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    if (-not (Test-Path -LiteralPath $cmake)) { throw "CMake not found on PATH or at $cmake. Install CMake 3.25 or newer." }
}
$ctest = Join-Path (Split-Path -Parent $cmake) 'ctest.exe'

# 2. WebView2 SDK (pinned like the CI workflow).
$wv = Join-Path $root 'third_party\webview2'
if (-not (Test-Path -LiteralPath (Join-Path $wv 'build\native\include\WebView2.h'))) {
    Write-Host "==> Fetching the WebView2 SDK $WebView2Version from nuget.org..."
    New-Item -ItemType Directory -Force -Path $wv | Out-Null
    $pkg = Join-Path ([IO.Path]::GetTempPath()) "webview2-$WebView2Version.zip"
    $url = "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/$WebView2Version/microsoft.web.webview2.$WebView2Version.nupkg"
    Invoke-WebRequest -Uri $url -OutFile $pkg -UseBasicParsing
    Expand-Archive -LiteralPath $pkg -DestinationPath $wv -Force
    Remove-Item -LiteralPath $pkg -Force
}

# 3. Build folder: short enough for MSBuild's file tracker.
if (-not $BuildDir) {
    $BuildDir = Join-Path $root 'build\native'
    if ($BuildDir.Length -gt 110) {
        $BuildDir = Join-Path $env:LOCALAPPDATA 'Orchard-build\native'
        Write-Host "==> This checkout's path is long; building in $BuildDir (MSBuild's 260-character limit)."
    }
}

Write-Host "==> Configuring ($Config) in $BuildDir"
& $cmake -S $root -B $BuildDir -A x64 "-DORCHARD_WEBVIEW2_DIR=$wv"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }
& $cmake --build $BuildDir --config $Config --parallel
if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)" }

$bin = Join-Path $BuildDir "bin\$Config"
Write-Host "==> Built: $bin"
Write-Host "    Package with: packaging\build-release.ps1 -BinDir `"$bin`" (needs the runtime parts too)"

if ($Test) {
    # Headless tests: no macOS runtime, no network. orchard_core_tests also needs WHPX and a Vulkan GPU.
    & $ctest --test-dir $BuildDir -C $Config --output-on-failure -E '^orchard_core_tests$'
    if ($LASTEXITCODE -ne 0) { throw "Tests failed ($LASTEXITCODE)" }
}
