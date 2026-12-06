# WSM One-Click Guest Provisioner (developer tool)
# Uses the locally built reims-ctl to fetch macOS directly from Apple's servers
# (no proprietary Apple binaries are redistributed with WSM) into <Root>\runtime,
# and optionally deploys wsm-guest-agent into the running guest over SSH.
# Paths are relative to the WSM checkout (-Root, default: the folder above scripts\).
param(
    [string]$VmName = "wsm-default",
    [string]$MacOsVersion = "tahoe",
    [switch]$DeployAgent,
    [string]$GuestUser = "user",
    [int]$SshPort = 2222,
    [string]$Root = (Split-Path -Parent $PSScriptRoot)
)

$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path -LiteralPath $Root).Path.TrimEnd('\')
$envScript = Join-Path $Root 'env.ps1'
if (Test-Path -LiteralPath $envScript) { . $envScript }

if ($DeployAgent) {
    $agent = Join-Path $Root 'src\wsm-guest-agent'
    Write-Host "==> Deploying wsm-guest-agent to guest ($GuestUser@127.0.0.1:$SshPort)..."
    scp -P $SshPort -o StrictHostKeyChecking=no `
        (Join-Path $agent 'wsm_guest_agent.m') `
        (Join-Path $agent 'com.wsm.guestagent.plist') `
        (Join-Path $agent 'install-in-guest.sh') `
        "${GuestUser}@127.0.0.1:/tmp/"
    ssh -p $SshPort -o StrictHostKeyChecking=no "${GuestUser}@127.0.0.1" "chmod +x /tmp/install-in-guest.sh && /tmp/install-in-guest.sh"
    Write-Host "==> Guest agent deployed and running!"
    exit 0
}

$reimsCtl = Get-Command reims-ctl -ErrorAction SilentlyContinue
if (-not $reimsCtl) {
    $candidate = Join-Path $Root 'cache\cargo\bin\reims-ctl.exe'
    if (Test-Path -LiteralPath $candidate) { $reimsCtl = $candidate }
    else { throw "reims-ctl.exe not found yet. Run scripts\build-reims-vgpu.ps1 first." }
}

$env:XDG_DATA_HOME = Join-Path $Root 'runtime'
Write-Host "==> Provisioning macOS ($MacOsVersion) VM '$VmName' into $($env:XDG_DATA_HOME) via reims-ctl..."
& $reimsCtl create $VmName --macos $MacOsVersion --start
