# Signs Orchard releases for the updater (see SECURITY.md, "Signed updates").
#
# GitHub's SHA-256 digest of a release asset only catches a damaged download: whoever can
# publish a release can publish a matching digest. A Orchard build that carries an update key
# installs only installers with a valid "<installer>.sig" made with the private half of it.
#
#   1. Once, make a key pair (keep the key file offline, e.g. in a password manager or a CI secret):
#        .\packaging\sign-update.ps1 -NewKey -KeyFile D:\keys\orchard-update-key.json
#      and put the printed public key into kUpdatePublicKey in src\orchard-runtime\src\updater.cpp
#      (or build with /DORCHARD_UPDATE_PUBLIC_KEY="..."), then release a build with it.
#   2. For every release, sign the installer and upload the .sig next to it:
#        .\packaging\sign-update.ps1 -Installer .\dist\Orchard-Setup-0.2.7.exe -KeyFile D:\keys\orchard-update-key.json
#        gh release upload v0.2.7 .\dist\Orchard-Setup-0.2.7.exe.sig
#
# The signature is ECDSA P-256 / SHA-256 (raw r||s, base64) over
#   "wsm-update-v1\n<installer file name>\n<lowercase SHA-256 hex>\n"
# so it also fixes the version: an older signed installer can't be served as a newer release.
# Works in Windows PowerShell 5.1 (.NET Framework 4.7+) and PowerShell 7.
[CmdletBinding(DefaultParameterSetName = 'Sign')]
param(
    [Parameter(ParameterSetName = 'New', Mandatory)][switch]$NewKey,
    [Parameter(ParameterSetName = 'Sign', Mandatory)][string]$Installer,
    [Parameter(Mandatory)][string]$KeyFile,
    # The release asset's name, when it differs from the file's own name.
    [Parameter(ParameterSetName = 'Sign')][string]$Name = ''
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Core
$curve = [System.Security.Cryptography.ECCurve+NamedCurves]::nistP256

function ConvertTo-B64([byte[]]$b) { [Convert]::ToBase64String($b) }

if ($NewKey) {
    if (Test-Path -LiteralPath $KeyFile) { throw "$KeyFile already exists; not overwriting a signing key." }
    $ec = [System.Security.Cryptography.ECDsa]::Create($curve)
    $p = $ec.ExportParameters($true)
    $public = ConvertTo-B64 ($p.Q.X + $p.Q.Y)
    $json = [ordered]@{ curve = 'P-256'; d = (ConvertTo-B64 $p.D); x = (ConvertTo-B64 $p.Q.X); y = (ConvertTo-B64 $p.Q.Y) } |
        ConvertTo-Json
    $dir = Split-Path -Parent ([IO.Path]::GetFullPath($KeyFile))
    if ($dir) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [IO.File]::WriteAllText([IO.Path]::GetFullPath($KeyFile), $json)
    Write-Host "Private key written to $KeyFile. Keep it secret and backed up: losing it means users of"
    Write-Host "builds with this key can only update by reinstalling."
    Write-Host ''
    Write-Host 'Public key (kUpdatePublicKey in src\orchard-runtime\src\updater.cpp):'
    Write-Output $public
    return
}

$key = Get-Content -LiteralPath $KeyFile -Raw | ConvertFrom-Json
if ($key.curve -ne 'P-256') { throw "$KeyFile isn't a Orchard update key." }
$params = New-Object System.Security.Cryptography.ECParameters
$params.Curve = $curve
$params.D = [Convert]::FromBase64String($key.d)
$q = New-Object System.Security.Cryptography.ECPoint
$q.X = [Convert]::FromBase64String($key.x)
$q.Y = [Convert]::FromBase64String($key.y)
$params.Q = $q
$ec = [System.Security.Cryptography.ECDsa]::Create($curve)
$ec.ImportParameters($params)

$file = (Resolve-Path -LiteralPath $Installer).Path
if (-not $Name) { $Name = Split-Path -Leaf $file }
$hex = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()
$message = [Text.Encoding]::UTF8.GetBytes("wsm-update-v1`n$Name`n$hex`n")
$sha = [System.Security.Cryptography.HashAlgorithmName]::SHA256
$signature = $ec.SignData($message, $sha)   # IEEE P1363: r||s, 64 bytes (what CNG verifies)
if ($signature.Length -ne 64 -or -not $ec.VerifyData($message, $signature, $sha)) { throw 'Signing failed.' }
$out = "$file.sig"
[IO.File]::WriteAllText($out, (ConvertTo-B64 $signature) + "`n")
Write-Host "Signed $Name (SHA-256 $hex)."
Write-Host "Upload $out to the release next to the installer."
Write-Output $out
