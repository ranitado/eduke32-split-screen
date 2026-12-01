# Creates the self-signed test certificate used to sign the sideload package.
#
# Xbox Dev Mode (Device Portal) installs test-signed packages without trusting
# the certificate, so any self-signed cert whose subject matches the manifest's
# Publisher (CN=Ranitado) works. The certificate is created in memory and written
# straight to a .pfx (no password); nothing is added to the Windows certificate store.
#
#   powershell -ExecutionPolicy Bypass -File platform\UWP\make_test_cert.ps1

$ErrorActionPreference = 'Stop'
$out = Join-Path $PSScriptRoot 'eduke32-uwp_TemporaryKey.pfx'
if (Test-Path $out) { Write-Host "Already exists: $out"; exit 0 }

$X509 = 'System.Security.Cryptography.X509Certificates'
$rsa = [System.Security.Cryptography.RSA]::Create(2048)
$req = New-Object "$X509.CertificateRequest" -ArgumentList 'CN=Ranitado', $rsa, ([System.Security.Cryptography.HashAlgorithmName]::SHA256), ([System.Security.Cryptography.RSASignaturePadding]::Pkcs1)

$req.CertificateExtensions.Add((New-Object "$X509.X509BasicConstraintsExtension" -ArgumentList $false, $false, 0, $true))
$req.CertificateExtensions.Add((New-Object "$X509.X509KeyUsageExtension" -ArgumentList ([System.Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature), $true))
$eku = New-Object System.Security.Cryptography.OidCollection
[void]$eku.Add((New-Object System.Security.Cryptography.Oid -ArgumentList '1.3.6.1.5.5.7.3.3'))  # code signing
$req.CertificateExtensions.Add((New-Object "$X509.X509EnhancedKeyUsageExtension" -ArgumentList $eku, $true))

$cert = $req.CreateSelfSigned([DateTimeOffset]::Now.AddDays(-1), [DateTimeOffset]::Now.AddYears(10))
[IO.File]::WriteAllBytes($out, $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx))
Write-Host "Wrote $out (thumbprint $($cert.Thumbprint))"
