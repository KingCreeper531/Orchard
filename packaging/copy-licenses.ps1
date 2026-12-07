# Copies the reviewed, version-controlled notice bundle into a release stage.
# No downloads, runtime changes or deletion. Missing required texts fail packaging.
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Stage,
    [Parameter(Mandatory = $true)][string]$QemuDir
)
$ErrorActionPreference = 'Stop'
$required = @(
    'LICENSE', 'NOTICE', 'ORCHARD.md', 'THIRD_PARTY_NOTICES.md',   # ORCHARD.md: what Orchard changed from WSM
    'LICENSES/third-party/GPL-2.0.txt', 'LICENSES/third-party/GPL-3.0.txt',
    'LICENSES/third-party/LGPL-3.0.txt', 'LICENSES/third-party/QEMU-COPYING.txt',
    'LICENSES/third-party/QEMU-LICENSE.txt', 'LICENSES/third-party/reims-vgpu-NOTICE.txt',
    'LICENSES/third-party/metal2vulkan-NOTICE.txt', 'LICENSES/third-party/maclator-LICENSE.txt',
    'LICENSES/third-party/rebar-LICENSE.txt', 'LICENSES/third-party/WebView2-LICENSE.txt',
    'LICENSES/third-party/WebView2-NOTICE.txt',
    'LICENSES/third-party/Mesa-LICENSE.txt', 'LICENSES/third-party/LLVM-LICENSE.txt'   # software Metal (runtime\metal-compat)
)
foreach ($relative in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $Root $relative) -PathType Leaf)) {
        throw "Missing required release license/notice: $relative"
    }
}
$edk = Join-Path $QemuDir 'share/edk2-licenses.txt'
if (-not (Test-Path -LiteralPath $edk -PathType Leaf)) { throw 'Missing required firmware notices: edk2-licenses.txt' }
foreach ($relative in $required) {
    $destination = Join-Path $Stage $relative
    New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $Root $relative) -Destination $destination -Force
}
New-Item -ItemType Directory -Path (Join-Path $Stage 'licenses') -Force | Out-Null
Copy-Item -LiteralPath $edk -Destination (Join-Path $Stage 'licenses/edk2-licenses.txt') -Force
