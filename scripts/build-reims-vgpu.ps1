# Builds steelbrain/reims-vgpu (metal2vulkan + reims-graphics-pci QEMU with WHPX)
# using a portable MSYS2 CLANG64 toolchain.
# Uses --profile minimal for Rust to avoid extracting 55,000+ rust-docs HTML files on HDD.
#
# Paths are relative to the Orchard checkout (-Root, default: the folder above scripts\), so the
# build works from any drive. Expected layout under -Root:
#   toolchains\msys64\        portable MSYS2 (CLANG64)
#   upstream\reims-vgpu\      a checkout of steelbrain/reims-vgpu (see THIRD_PARTY_NOTICES.md)
#   cache\, runtime\          created as needed (cargo, rustup, temp files, reims-ctl data)
# An optional env.ps1 in -Root is dot-sourced first, for machine-specific settings.
param([string]$Root = (Split-Path -Parent $PSScriptRoot))

$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path -LiteralPath $Root).Path.TrimEnd('\')
$envScript = Join-Path $Root 'env.ps1'
if (Test-Path -LiteralPath $envScript) { . $envScript }

# C:\path\to\Orchard -> /c/path/to/Orchard (MSYS2 form).
function ConvertTo-MsysPath([string]$p) {
    $full = [IO.Path]::GetFullPath($p)
    '/' + $full.Substring(0, 1).ToLowerInvariant() + ($full.Substring(2) -replace '\\', '/')
}

$msysBash = Join-Path $Root 'toolchains\msys64\usr\bin\bash.exe'
if (-not (Test-Path -LiteralPath $msysBash)) {
    throw "MSYS2 not found at $(Join-Path $Root 'toolchains\msys64'). Extract a portable MSYS2 there first."
}
$reimsSrc = Join-Path $Root 'upstream\reims-vgpu'
if (-not (Test-Path -LiteralPath $reimsSrc)) {
    throw "reims-vgpu checkout not found at $reimsSrc (git clone https://github.com/steelbrain/reims-vgpu there)."
}

$cache = Join-Path $Root 'cache'
foreach ($d in 'cargo', 'rustup', 'tmp') { New-Item -ItemType Directory -Force -Path (Join-Path $cache $d) | Out-Null }
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'runtime') | Out-Null

$env:MSYSTEM = "CLANG64"
$env:CHERE_INVOKING = "1"
$env:REIMS_INSTALL_SKIP_HOST_CHECKS = "1"
$env:CARGO_HOME = Join-Path $cache 'cargo'
$env:RUSTUP_HOME = Join-Path $cache 'rustup'

# Verify whether rustc actually works; if not, install minimal Rust toolchain cleanly
$rustc = Join-Path $cache 'cargo\bin\rustc.exe'
$rustcOk = $false
if (Test-Path -LiteralPath $rustc) {
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & $rustc --version *> $null
    if ($LASTEXITCODE -eq 0) { $rustcOk = $true }
    $ErrorActionPreference = $prevEap
}

if (-not $rustcOk) {
    Write-Host "==> Installing minimal Rust toolchain (x86_64-pc-windows-gnullvm, skipping rust-docs)..."
    foreach ($d in 'rustup\tmp', 'rustup\toolchains') {
        $p = Join-Path $cache $d
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue }
    }
    $rustupInit = Join-Path $cache 'tmp\rustup-init.exe'
    if (-not (Test-Path -LiteralPath $rustupInit)) {
        Invoke-WebRequest -Uri "https://win.rustup.rs/x86_64" -OutFile $rustupInit
    }
    & $rustupInit -y --profile minimal --default-host x86_64-pc-windows-gnullvm --no-modify-path
    if ($LASTEXITCODE -ne 0) { throw "rustup-init failed with exit code $LASTEXITCODE" }
}

$m = @{
    cache   = ConvertTo-MsysPath $cache
    runtime = ConvertTo-MsysPath (Join-Path $Root 'runtime')
    reims   = ConvertTo-MsysPath $reimsSrc
}
Write-Host "==> Running reims-vgpu scripts/install-ctl.sh in $reimsSrc ..."
$script = "export CARGO_HOME='$($m.cache)/cargo' RUSTUP_HOME='$($m.cache)/rustup' XDG_CACHE_HOME='$($m.cache)' " +
          "XDG_DATA_HOME='$($m.runtime)' TMPDIR='$($m.cache)/tmp' PATH=`"$($m.cache)/cargo/bin:`$PATH`" && " +
          "cd '$($m.reims)' && scripts/install-ctl.sh --yes"
& $msysBash -lc $script
if ($LASTEXITCODE -ne 0) {
    throw "reims-vgpu build failed with exit code $LASTEXITCODE"
}

Write-Host "==> reims-vgpu + QEMU WHPX build complete!"
