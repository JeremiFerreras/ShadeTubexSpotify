[CmdletBinding()]
param(
    [ValidateSet("Register", "Unregister")]
    [string]$Action = "Register",
    [Parameter(Mandatory = $true)]
    [string]$AppDirectory
)

$ErrorActionPreference = "Stop"
$appDir = [System.IO.Path]::GetFullPath($AppDirectory)
$msixPath = Join-Path $appDir "ShadeTube.Identity.msix"
$certificatePath = Join-Path $appDir "ShadeTube.Developer.cer"

if ($Action -eq "Register" -and [Environment]::OSVersion.Version.Build -lt 19041) {
    throw "ShadeTube's Spotify Desktop media-control integration requires Windows 10 build 19041 or later."
}
if (-not (Test-Path $msixPath -PathType Leaf) -or -not (Test-Path $certificatePath -PathType Leaf)) {
    throw "The sparse identity package or its public signing certificate is missing from '$appDir'."
}
foreach ($assetName in @("StoreLogo.png", "Square150x150Logo.png", "Square44x44Logo.png")) {
    if (-not (Test-Path (Join-Path $appDir $assetName) -PathType Leaf)) {
        throw "The sparse package external logo '$assetName' is missing from '$appDir'."
    }
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::OpenRead($msixPath)
try {
    $manifestEntry = $archive.GetEntry("AppxManifest.xml")
    if (-not $manifestEntry) { throw "The sparse identity package has no AppxManifest.xml." }
    $reader = [System.IO.StreamReader]::new($manifestEntry.Open())
    try { [xml]$manifest = $reader.ReadToEnd() }
    finally { $reader.Dispose() }
}
finally {
    $archive.Dispose()
}

$identity = $manifest.SelectSingleNode("/*[local-name()='Package']/*[local-name()='Identity']")
if (-not $identity) { throw "The sparse identity manifest has no Package/Identity element." }
$packageName = $identity.GetAttribute("Name")
$publisher = $identity.GetAttribute("Publisher")
if ([string]::IsNullOrWhiteSpace($packageName) -or [string]::IsNullOrWhiteSpace($publisher)) {
    throw "The sparse identity manifest has an incomplete package identity."
}

$certificate = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new($certificatePath)
if ($certificate.Subject -ne $publisher) {
    $certificate.Dispose()
    throw "The identity package publisher '$publisher' does not match the certificate subject."
}

$store = [System.Security.Cryptography.X509Certificates.X509Store]::new(
    "TrustedPeople",
    [System.Security.Cryptography.X509Certificates.StoreLocation]::CurrentUser
)
$store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite)
try {
    $trusted = $store.Certificates.Find(
        [System.Security.Cryptography.X509Certificates.X509FindType]::FindByThumbprint,
        $certificate.Thumbprint,
        $false
    )

    if ($Action -eq "Register") {
        $addedCertificate = $false
        try {
            if ($trusted.Count -eq 0) {
                # Only the public certificate is trusted, only for this Windows user. No private key is distributed.
                $store.Add($certificate)
                $addedCertificate = $true
            }

            # The package name is read from the signed MSIX; no identity string is duplicated in setup code.
            # ForceUpdateFromAnyVersion updates an existing sparse registration in place. Windows keeps the
            # previously registered package if deployment of the update fails.
            Add-AppxPackage -Path $msixPath -ExternalLocation $appDir -ForceUpdateFromAnyVersion

            $registered = Get-AppxPackage -Name $packageName
            if (-not $registered) {
                throw "Windows did not register the ShadeTube sparse identity package."
            }
            if ($registered.Publisher -ne $publisher) {
                throw "Windows registered the package with an unexpected publisher."
            }
            Write-Host "Registered $packageName for external location $appDir"
        }
        catch {
            if ($addedCertificate) { $store.Remove($certificate) }
            throw
        }
    }
    else {
        Get-AppxPackage -Name $packageName | Remove-AppxPackage
        $remaining = Get-AppxPackage -Name $packageName
        if ($remaining) { throw "Windows did not remove the ShadeTube sparse identity package." }

        if ($trusted.Count -gt 0) {
            $store.Remove($certificate)
        }
        Write-Host "Unregistered $packageName and removed its per-user public certificate trust"
    }
}
finally {
    $store.Close()
    $certificate.Dispose()
}
