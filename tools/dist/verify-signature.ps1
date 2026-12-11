# Checks a Klytotech download on Windows: its SHA-256 against
# SHA256SUMS.txt and, for signed files, that the signer's thumbprint is the
# published one (docs/install.md).
#
#   .\verify-signature.ps1 -File Klytotech-1.0.1-windows-x64-setup.exe `
#       -Sums SHA256SUMS.txt -Thumbprint <published thumbprint>
param(
    [Parameter(Mandatory = $true)][string]$File,
    [string]$Sums = "SHA256SUMS.txt",
    [string]$Thumbprint
)
$ok = $true
$name = Split-Path $File -Leaf
$hash = (Get-FileHash $File -Algorithm SHA256).Hash.ToLower()
$line = Get-Content $Sums | Where-Object { $_ -match "\s\*?$([regex]::Escape($name))$" } | Select-Object -First 1
if (-not $line) { Write-Host "No checksum for $name in $Sums"; $ok = $false }
elseif ($line.Split(" ")[0].ToLower() -ne $hash) { Write-Host "CHECKSUM MISMATCH: $name"; $ok = $false }
else { Write-Host "checksum ok: $hash" }
if ($name -match "\.(exe|dll)$") {
    $sig = Get-AuthenticodeSignature $File
    if (-not $sig.SignerCertificate) { Write-Host "NOT SIGNED: $name"; $ok = $false }
    else {
        Write-Host "signer: $($sig.SignerCertificate.Subject), thumbprint $($sig.SignerCertificate.Thumbprint)"
        Write-Host "status: $($sig.Status) (UnknownError / NotTrusted is expected for a self-signed certificate)"
        if ($Thumbprint -and $sig.SignerCertificate.Thumbprint -ne $Thumbprint.Replace(" ", "").ToUpper()) {
            Write-Host "THUMBPRINT MISMATCH"; $ok = $false
        }
    }
}
if ($ok) { Write-Host "OK" } else { exit 1 }
