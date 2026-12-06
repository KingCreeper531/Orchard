# Puts a locally built WSM (build.ps1) into an installed official WSM, for testing changes
# against a real macOS runtime without building QEMU, reims-ctl or the GPU firmware.
#
#   .\scripts\dev-swap.ps1             swap in this checkout's build (backs up the original once)
#   .\scripts\dev-swap.ps1 -Restore    put the installed release's own files back
#
# What is replaced: bin\wsm.exe, wsmd.exe, WsmManager.exe, wsmlaunch.exe (all four together:
# their local-API key handshake must match), ui\ (the Manager pages) and src\wsm-guest\ (the
# scripts WSM copies into macOS). The runtime, QEMU, firmware and the macOS disk are untouched.
#
# macOS must be stopped first (tray icon > Stop macOS): this script refuses while the runtime's
# QEMU is running rather than kill it, which could damage the macOS disk.
param(
    [string]$BinDir = "",
    [string]$Install = (Join-Path $env:LOCALAPPDATA 'Programs\WSM'),
    [switch]$Restore
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exes = 'wsm.exe', 'wsmd.exe', 'WsmManager.exe', 'wsmlaunch.exe'
$backup = Join-Path $Install 'dev-backup'
$marker = Join-Path $Install 'dev-build.txt'

if (-not (Test-Path -LiteralPath (Join-Path $Install 'bin\wsmd.exe'))) {
    throw "No WSM installation at $Install (bin\wsmd.exe is missing). Install the official release first, or pass -Install."
}
if (-not (Test-Path -LiteralPath (Join-Path $Install 'runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64.exe'))) {
    throw "$Install has no runtime components (QEMU). Is it a complete WSM installation?"
}

# Refuse while macOS runs from this installation.
$qemu = Get-CimInstance Win32_Process -Filter "Name='qemu-system-x86_64.exe'" |
    Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($Install, [StringComparison]::OrdinalIgnoreCase) }
if ($qemu) { throw 'macOS is running. Stop it first (WSM tray icon > Stop macOS), then run this again.' }

# WSM's own programs can be closed safely once macOS is stopped.
foreach ($n in 'WsmManager', 'wsmlaunch', 'wsmd', 'wsm') {
    Get-Process -Name $n -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -and $_.Path.StartsWith($Install, [StringComparison]::OrdinalIgnoreCase) } |
        Stop-Process -Force
}
Start-Sleep -Milliseconds 800

function Copy-Tree([string]$from, [string]$to) {
    if (Test-Path -LiteralPath $to) { Remove-Item -LiteralPath $to -Recurse -Force }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
    Copy-Item -LiteralPath $from -Destination $to -Recurse -Force
}

if ($Restore) {
    if (-not (Test-Path -LiteralPath $backup)) { throw "Nothing to restore: $backup doesn't exist." }
    foreach ($e in $exes) { Copy-Item -LiteralPath (Join-Path $backup "bin\$e") -Destination (Join-Path $Install "bin\$e") -Force }
    Copy-Tree (Join-Path $backup 'ui') (Join-Path $Install 'ui')
    Copy-Tree (Join-Path $backup 'wsm-guest') (Join-Path $Install 'src\wsm-guest')
    Remove-Item -LiteralPath $backup -Recurse -Force
    if (Test-Path -LiteralPath $marker) { Remove-Item -LiteralPath $marker -Force }
    Write-Host "==> Restored the installed release's files in $Install."
    exit 0
}

# The build to swap in: -BinDir, else where build.ps1 puts it.
if (-not $BinDir) {
    $candidates = @((Join-Path $root 'build\native\bin\Release'), (Join-Path $env:LOCALAPPDATA 'WSM-build\native\bin\Release'),
                    (Join-Path $root 'dist\dev-build'))
    $BinDir = $candidates | Where-Object { Test-Path -LiteralPath (Join-Path $_ 'wsmd.exe') } | Select-Object -First 1
    if (-not $BinDir) { throw 'No build found. Run .\build.ps1 first (or pass -BinDir).' }
}
foreach ($e in $exes) {
    if (-not (Test-Path -LiteralPath (Join-Path $BinDir $e))) { throw "$e is missing from $BinDir. Run .\build.ps1 first." }
}

# Back up the release's own files once, so -Restore always returns to the official build.
if (-not (Test-Path -LiteralPath $backup)) {
    New-Item -ItemType Directory -Force -Path (Join-Path $backup 'bin') | Out-Null
    foreach ($e in $exes) { Copy-Item -LiteralPath (Join-Path $Install "bin\$e") -Destination (Join-Path $backup "bin\$e") }
    Copy-Item -LiteralPath (Join-Path $Install 'ui') -Destination (Join-Path $backup 'ui') -Recurse
    Copy-Item -LiteralPath (Join-Path $Install 'src\wsm-guest') -Destination (Join-Path $backup 'wsm-guest') -Recurse
    Write-Host "==> Backed up the installed release to $backup"
}

# Copied over the installed files rather than in place of them: a file only the release has stays
# (and is listed), so nothing setup might need goes missing.
function Copy-Over([string]$from, [string]$to) {
    if (Test-Path -LiteralPath $to) {
        $ours = @(Get-ChildItem -LiteralPath $from -Recurse -File | ForEach-Object { $_.FullName.Substring($from.Length) })
        Get-ChildItem -LiteralPath $to -Recurse -File | Where-Object { $ours -notcontains $_.FullName.Substring($to.Length) } |
            ForEach-Object { Write-Host "    kept (only in the release): $($_.FullName)" }
    }
    New-Item -ItemType Directory -Force -Path $to | Out-Null
    Copy-Item -Path (Join-Path $from '*') -Destination $to -Recurse -Force
}

foreach ($e in $exes) { Copy-Item -LiteralPath (Join-Path $BinDir $e) -Destination (Join-Path $Install "bin\$e") -Force }
Copy-Over (Join-Path $root 'src\wsm-manager') (Join-Path $Install 'ui')
foreach ($d in 'agent', 'provision') {
    Copy-Over (Join-Path $root "src\wsm-guest\$d") (Join-Path $Install "src\wsm-guest\$d")
}
# An automatic update would install a release over the swapped-in build: turn it off.
$auto = Join-Path $Install 'runtime\config\auto-update'
if (Test-Path -LiteralPath $auto) {
    Remove-Item -LiteralPath $auto -Force
    Write-Host '==> Turned off automatic updates (they would replace this build). Turn them back on in Settings after -Restore.'
}
$commit = 'unknown'
try {
    $ErrorActionPreference = 'Continue'
    $out = & git -C $root rev-parse --short HEAD 2>$null
    if ($LASTEXITCODE -eq 0 -and $out) { $commit = "$out".Trim() }
} catch {} finally { $ErrorActionPreference = 'Stop' }
# A copied build without .git can carry its commit in commit.txt.
$stamp = Join-Path $BinDir 'commit.txt'
if ($commit -eq 'unknown' -and (Test-Path -LiteralPath $stamp)) { $commit = (Get-Content -LiteralPath $stamp -TotalCount 1).Trim() }
"Local build $commit from $root, swapped in $(Get-Date -Format s). Undo: scripts\dev-swap.ps1 -Restore" |
    Set-Content -LiteralPath $marker -Encoding utf8
Write-Host "==> Swapped in the build from $BinDir (commit $commit). Start WSM from the Start menu."
