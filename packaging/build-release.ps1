# Orchard release packager.
#
# Builds dist\Orchard-<ver>-win64\ (and a .zip of it): everything a clean Windows PC needs to set up
# the macOS runtime and run Mac apps, and nothing from this machine (no runtime disk, no apps
# list, no browser cache, no keys). macOS itself is never shipped: setup downloads it from Apple
# on the user's PC.
#
# Layout (paths the code resolves relative to the install root):
#   bin\                      orchard.exe, orchardd.exe, OrchardManager.exe, orchardlaunch.exe
#   ui\                       the Orchard library and setup wizard
#   src\orchard-guest\...         scripts Orchard copies into macOS (install, trim, shrink, first boot)
#   cache\cargo\bin\          reims-ctl.exe + reims-util.exe (runtime owner, OpenCore builder)
#   runtime\reims-ctl\qemu\current\   QEMU with reims-vgpu, x86-64 only, debug info stripped
#   runtime\reims-ctl\prebuilt\       the GPU option ROM and macOS GPU kexts
#   runtime\metal-compat\             software Metal for cards below Vulkan 1.3 (Mesa lavapipe + Orchard's layer)
#   licenses\
#
# -FromInstall <Orchard folder> takes the runtime parts (reims-ctl, QEMU, GPU files, QEMU patch notes)
# from an installed Orchard instead of a full build tree, so Orchard programs built with build.ps1 can be
# packaged without building QEMU. Only those folders are read; never macOS, apps or settings.
param([string]$Version = "", [switch]$NoZip, [string]$BinDir = "", [string]$QemuDir = "", [string]$FromInstall = "", [string]$MesaDir = "")

$ErrorActionPreference = 'Stop'
$root  = Split-Path -Parent $PSScriptRoot
if (-not $Version) {
    # The version the programs report.
    $hpp = Get-Content -Raw (Join-Path $root 'src\orchard-runtime\include\orchard\version.hpp')
    if ($hpp -notmatch 'kOrchardVersion\s*=\s*"([^"]+)"') { throw 'kOrchardVersion not found in version.hpp' }
    $Version = $Matches[1]
}
$runtimeRoot = $root
if ($FromInstall) {
    $runtimeRoot = (Get-Item -LiteralPath $FromInstall).FullName
    if (-not (Test-Path -LiteralPath (Join-Path $runtimeRoot 'cache\cargo\bin\reims-ctl.exe'))) {
        throw "$runtimeRoot is not a Orchard installation (cache\cargo\bin\reims-ctl.exe is missing)"
    }
}
if ($Version -notmatch '^[0-9A-Za-z][0-9A-Za-z._-]*$') { throw 'Invalid package version' }
$stage = Join-Path $root "dist\Orchard-$Version-win64"
$zip   = Join-Path $root "dist\Orchard-$Version-win64.zip"
$strip = Join-Path $root "toolchains\msys64\clang64\bin\llvm-strip.exe"
if (-not $BinDir) {
    # Where build.ps1 puts this checkout's build (the same rule: a deep checkout builds under
    # %LOCALAPPDATA%), and only if that build really is of this checkout.
    $buildDir = Join-Path $root 'build\native'
    if ($buildDir.Length -gt 110) { $buildDir = Join-Path $env:LOCALAPPDATA 'Orchard-build\native' }
    $BinDir = Join-Path $buildDir 'bin\Release'
    if (-not (Test-Path -LiteralPath (Join-Path $BinDir 'orchardd.exe'))) { throw "No build in ${BinDir}: run .\build.ps1 first, or pass -BinDir" }
    $cache = Join-Path $buildDir 'CMakeCache.txt'
    $source = if (Test-Path -LiteralPath $cache) { (Select-String -LiteralPath $cache -Pattern '^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$').Matches.Groups[1].Value } else { '' }
    if (-not $source -or [IO.Path]::GetFullPath($source.Replace('/', '\')).TrimEnd('\') -ne [IO.Path]::GetFullPath($root).TrimEnd('\')) {
        throw "$buildDir was built from another folder ($source). Run .\build.ps1 here, or pass -BinDir."
    }
}

function Copy-Dir($from, $to, [string[]]$excludeFiles = @(), [string[]]$excludeDirs = @()) {
    New-Item -ItemType Directory -Force -Path $to | Out-Null
    $args = @($from, $to, '/E', '/NFL', '/NDL', '/NJH', '/NJS', '/NP', '/R:1', '/W:1')
    if ($excludeFiles.Count) { $args += '/XF'; $args += $excludeFiles }
    if ($excludeDirs.Count)  { $args += '/XD'; $args += $excludeDirs }
    & robocopy @args | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "copy failed: $from -> $to (robocopy $LASTEXITCODE)" }
}

# Fresh stage every time: an old stage once picked up a WebView2 browser cache.
$distRoot = [IO.Path]::GetFullPath((Join-Path $root 'dist')) + [IO.Path]::DirectorySeparatorChar
if (-not [IO.Path]::GetFullPath($stage).StartsWith($distRoot, [StringComparison]::OrdinalIgnoreCase)) { throw 'Stage must remain inside dist' }
if (Test-Path $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path "$stage\bin", "$stage\ui", "$stage\licenses" | Out-Null

# 1. Orchard itself.
foreach ($exe in 'orchard.exe', 'orchardd.exe', 'OrchardManager.exe', 'orchardlaunch.exe') {
    $p = Join-Path $BinDir $exe
    if (-not (Test-Path $p)) { throw "missing $exe - build first (cmake --build build\native)" }
    Copy-Item $p "$stage\bin\" -Force
}
Copy-Dir (Join-Path $root 'src\orchard-manager') "$stage\ui"
foreach ($d in 'agent', 'provision') {
    Copy-Dir (Join-Path $root "src\orchard-guest\$d") "$stage\src\orchard-guest\$d"
}

# 2. The runtime owner.
New-Item -ItemType Directory -Force -Path "$stage\cache\cargo\bin" | Out-Null
foreach ($exe in 'reims-ctl.exe', 'reims-util.exe') { Copy-Item (Join-Path $runtimeRoot "cache\cargo\bin\$exe") "$stage\cache\cargo\bin\" -Force }
Copy-Dir (Join-Path $runtimeRoot 'runtime\reims-ctl\prebuilt') "$stage\runtime\reims-ctl\prebuilt"

# 3. QEMU, as a real folder (reims-ctl loads qemu\current\bin\qemu-system-x86_64.exe).
#    Only what an x86-64 macOS guest uses: no firmware for other CPUs, no second (windowless)
#    QEMU build, no developer tools.
if (-not $QemuDir) { $QemuDir = Join-Path $runtimeRoot 'runtime\reims-ctl\qemu\current' }
$qemu = (Get-Item -LiteralPath $QemuDir).FullName
$t = (Get-Item $qemu).Target; if ($t) { $qemu = @($t)[0] }
$otherCpus = @('edk2-aarch64-*', 'edk2-riscv64-*', 'edk2-loongarch64-*', 'hexagon*', 'hppa-firmware*', 'openbios-*',
               's390-ccw.img', 'slof.bin', 'skiboot.lid', 'u-boot*', 'palcode-clipper', 'opensbi-*', 'npcm*',
               'ast27x0_bootrom.bin', 'QEMU,*.bin', 'vof*.bin', 'pnv-pnor.bin', 'qemu_vga.ndrv', 'dtb')
$devTools  = @('qemu-system-x86_64w.exe', 'qemu-io.exe', 'qemu-nbd.exe', 'qemu-storage-daemon.exe', 'qemu-edid.exe',
               'elf2dmp.exe', '*.exe.debug-orig', '*.pdb', '*.log', '*.jsonl')
Copy-Dir $qemu "$stage\runtime\reims-ctl\qemu\current" ($otherCpus + $devTools) @('include')
# These two files are required by the bundled x86-64 QEMU command line. A package
# without them starts reims-ctl but fails before the guest is created (issue #38).
foreach ($asset in 'share\kvmvapic.bin', 'share\efi-virtio.rom') {
    $p = Join-Path "$stage\runtime\reims-ctl\qemu\current" $asset
    if (-not (Test-Path $p -PathType Leaf)) { throw "missing required QEMU runtime asset in package: $asset" }
}
# The QEMU build must carry Orchard's WHPX fixes (nested-virtualization fallback, startup IPIs for
# the extra vCPUs). 0.2.5 was packaged from an older build without them and failed with
# "WHPX: Failed to create a virtual processor" on some PCs (issue #138).
$qexe = [System.IO.File]::ReadAllBytes("$stage\runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64.exe")
$qtext = [System.Text.Encoding]::ASCII.GetString($qexe)
foreach ($marker in 'whpx_forward_startup_ipis', 'continuing without nested virt') {
    if (-not $qtext.Contains($marker)) { throw "bundled QEMU lacks the WHPX fix '$marker': build from the fixed QEMU (-QemuDir)" }
}
if (Test-Path $strip) {
    Get-ChildItem "$stage\runtime\reims-ctl\qemu\current\bin\*.exe" | ForEach-Object { & $strip --strip-debug $_.FullName }
} else { Write-Warning "llvm-strip not found: QEMU ships with debug info (~170 MB more)" }

# 3b. Software Metal (cards below Vulkan 1.3): Mesa's lavapipe driver, unmodified, from -MesaDir
#     (the x64 folder of mesa-dist-win's MSVC release; default: the installation's copy), and
#     Orchard's QPC time-domain layer from this build.
if (-not $MesaDir -and $FromInstall) { $MesaDir = Join-Path $runtimeRoot 'runtime\metal-compat' }
if (-not $MesaDir) { throw 'Pass -MesaDir: the folder with vulkan_lvp.dll and lvp_icd.x86_64.json' }
$mc = "$stage\runtime\metal-compat"
New-Item -ItemType Directory -Force -Path $mc | Out-Null
foreach ($f in 'vulkan_lvp.dll', 'lvp_icd.x86_64.json') {
    $p = Join-Path $MesaDir $f
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "missing software Metal file $f in $MesaDir" }
    Copy-Item -LiteralPath $p $mc -Force
}
if ((Get-Content -Raw (Join-Path $mc 'lvp_icd.x86_64.json')) -notmatch 'vulkan_lvp\.dll') { throw 'lvp_icd.x86_64.json does not name vulkan_lvp.dll' }
foreach ($f in 'orchard_qpc_layer.dll', 'VkLayer_orchard_qpc.json') {
    $p = Join-Path $BinDir $f
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "missing $f in $BinDir - build first" }
    Copy-Item -LiteralPath $p $mc -Force
}

# 4. Licences (QEMU is GPL-2.0: its source is the reims-vgpu checkout's QEMU tree).
& (Join-Path $PSScriptRoot 'copy-licenses.ps1') -Root $root -Stage $stage -QemuDir $qemu
foreach ($l in @(@('upstream\reims-vgpu\LICENSE', 'LICENSE-reims-vgpu.txt'), @('upstream\metal2vulkan\LICENSE', 'LICENSE-metal2vulkan.txt'),
                 @('upstream\maclator\LICENSE', 'LICENSE-maclator.txt'), @('upstream\rebar\LICENSE', 'LICENSE-rebar.txt'))) {
    $p = Join-Path $root $l[0]; if (Test-Path $p) { Copy-Item $p (Join-Path "$stage\licenses" $l[1]) }
}
foreach ($l in Get-ChildItem $qemu -File -Filter 'COPYING*' -ErrorAction SilentlyContinue) { Copy-Item $l.FullName "$stage\licenses\QEMU-$($l.Name).txt" }
foreach ($l in @('edk2-licenses.txt')) { $p = Join-Path $qemu "share\$l"; if (Test-Path $p) { Copy-Item $p "$stage\licenses\$l" } }
# QEMU's source and patch notes (GPL) must describe the QEMU shipped: one set, never a mix. QEMU
# from an installed release comes with that release's own notes.
$installPatches = Join-Path $runtimeRoot 'licenses\qemu-patches'
if ($FromInstall -and (Test-Path -LiteralPath $installPatches)) {
    Copy-Dir $installPatches "$stage\licenses\qemu-patches"
} elseif ($QemuDir -and (Test-Path (Join-Path $PSScriptRoot 'patches\QEMU-SOURCES.txt'))) {
    if ($FromInstall) { Write-Warning "$FromInstall has no licenses\qemu-patches: shipping this checkout's QEMU notes; check they match its QEMU" }
    Copy-Dir (Join-Path $PSScriptRoot 'patches') "$stage\licenses\qemu-patches"
}

# 5. Nothing personal may be in the package.
$leaks = Get-ChildItem $stage -Recurse -Force | Where-Object {
    $_.FullName -match '\\(webview2|EBWebView|vms|installers|base|snapshots)(\\|$)' -or
    $_.Name -in @('apps.json', 'id_ed25519', 'id_ed25519.pub', 'password', 'runtime-ready.json', 'license-acceptance.json', 'recent-apps.txt') -or
    $_.Extension -in @('.qcow2', '.img', '.dmg')
}
if ($leaks) { $leaks | ForEach-Object { Write-Host "  leak: $($_.FullName)" }; throw "the package contains files from this machine" }

$size = (Get-ChildItem $stage -Recurse -File | Measure-Object Length -Sum).Sum
Write-Host ("Staged {0} ({1:N0} MB)" -f $stage, ($size / 1MB))
if (-not $NoZip) {
    if (Test-Path $zip) { Remove-Item -Force $zip }
    & "$env:SystemRoot\System32\tar.exe" -a -cf $zip -C (Split-Path $stage) (Split-Path $stage -Leaf)
    if ($LASTEXITCODE -ne 0) { throw "zip failed" }
    Write-Host ("Packaged {0} ({1:N0} MB)" -f $zip, ((Get-Item $zip).Length / 1MB))
}
