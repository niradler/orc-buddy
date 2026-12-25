#requires -Version 7.2
# Offline maintainer tool. Only public release assets are written in the checkout.
[CmdletBinding(DefaultParameterSetName='Sign')]
param(
    [Parameter(Mandatory,ParameterSetName='Init')][switch]$Initialize,
    [Parameter(Mandatory,ParameterSetName='Sign')][ValidateSet('fnk0104b','cyd','cyd-st7789')][string]$Board,
    [Parameter(ParameterSetName='Sign')][string]$Python = 'python'
)
$ErrorActionPreference = 'Stop'
if (!$IsWindows) { throw 'This signing tool uses Windows user protection.' }
$scope = [Security.Cryptography.DataProtectionScope]::CurrentUser
$secret = Join-Path $HOME '.orc/buddy-release.dpapi'
$pin = Join-Path $PSScriptRoot 'src/release_key.inc'
$signer = [Security.Cryptography.ECDsa]::Create([Security.Cryptography.ECCurve+NamedCurves]::nistP256)
try {
    if ($Initialize) {
        if ((Get-Content -LiteralPath $pin -Raw).Trim() -ne '""') {
            throw 'A release public key is already pinned.'
        }
        $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($secret))
        $private = $signer.ExportPkcs8PrivateKey()
        $protected = [Security.Cryptography.ProtectedData]::Protect($private, $null, $scope)
        $stream = [IO.File]::Open($secret, [IO.FileMode]::CreateNew)
        try { $stream.Write($protected, 0, $protected.Length) } finally { $stream.Dispose() }
        $public = [Convert]::ToBase64String($signer.ExportSubjectPublicKeyInfo())
        [IO.File]::WriteAllText($pin, ('"' + $public + '"' + "`n"))
        Write-Output 'Pinned the public key. Rebuild firmware before signing a release.'
        return
    }
    $private = [Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($secret), $null, $scope)
    $count = 0
    $signer.ImportPkcs8PrivateKey($private, [ref]$count)
    $public = [Convert]::ToBase64String($signer.ExportSubjectPublicKeyInfo())
    if ($count -ne $private.Length -or $public -cne (Get-Content -LiteralPath $pin -Raw | ConvertFrom-Json)) {
        throw 'Signing key does not match the pinned key.'
    }
    Push-Location -LiteralPath $PSScriptRoot
    try {
        $dir = Join-Path $PSScriptRoot ".pio/build/$Board"
        $output = Join-Path $dir "buddy-$Board"
        $payload = @'
import base64,json,sys
from pathlib import Path
from releases import describe, signed_bytes, PUBLIC_KEY
board=sys.argv[1]
folder=Path('.pio/build')/board
image=(folder/'firmware.bin').read_bytes()
info=describe(image,board,6553600 if board=='fnk0104b' else 1310720)
pin=json.loads(PUBLIC_KEY.read_text(encoding='ascii'))
if not pin or pin.encode('ascii') not in image:
    raise ValueError('Rebuild with the pinned public key')
(folder/f'buddy-{board}.bin').write_bytes(image)
print(json.dumps([info,base64.b64encode(signed_bytes(info)).decode()]))
'@ | & $Python -E -s - $Board
        if ($LASTEXITCODE) { throw 'Production image validation failed.' }
        $info, $message = $payload | ConvertFrom-Json
        $signature = $signer.SignData([Convert]::FromBase64String($message),
            [Security.Cryptography.HashAlgorithmName]::SHA256,
            [Security.Cryptography.DSASignatureFormat]::Rfc3279DerSequence)
        $info | Add-Member -NotePropertyName signature -NotePropertyValue ([Convert]::ToBase64String($signature))
        [IO.File]::WriteAllText("$output.json", ($info | ConvertTo-Json -Compress))
        Write-Output "Prepared buddy-$Board.bin and buddy-$Board.json in .pio/build/$Board"
    } finally { Pop-Location }
} finally {
    if ($private) { [Array]::Clear($private, 0, $private.Length) }
    $signer.Dispose()
}
