[CmdletBinding()]
param(
    [ValidateSet("Register", "Unregister")]
    [string]$Action = "Register",
    [Parameter(Mandatory = $true)]
    [string]$AppDirectory,
    [string]$PackageName = "ShadeTube.Identity"
)

$ErrorActionPreference = "Stop"
$appDir = [System.IO.Path]::GetFullPath($AppDirectory)
$msixPath = Join-Path $appDir "ShadeTube.Identity.msix"
$certificatePath = Join-Path $appDir "ShadeTube.Developer.cer"
$statePath = "HKCU:\Software\ShadeTube\SparseIdentity"

$state = $null
if (Test-Path $statePath) {
    $state = Get-ItemProperty -Path $statePath
}
$previouslyManagedThumbprints = @()
if ($state -and $state.TrustedThumbprints) {
    $previouslyManagedThumbprints = @($state.TrustedThumbprints)
}

function Read-SparsePackageIdentity([string]$Path) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [System.IO.Compression.ZipFile]::OpenRead($Path)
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
    $name = $identity.GetAttribute("Name")
    $publisher = $identity.GetAttribute("Publisher")
    if ([string]::IsNullOrWhiteSpace($name) -or [string]::IsNullOrWhiteSpace($publisher)) {
        throw "The sparse identity manifest has an incomplete package identity."
    }
    return [pscustomobject]@{ Name = $name; Publisher = $publisher }
}

function Remove-ManagedCertificate([System.Security.Cryptography.X509Certificates.X509Store]$Store, [string]$Thumbprint) {
    if ([string]::IsNullOrWhiteSpace($Thumbprint)) { return }
    $certificates = $Store.Certificates.Find(
        [System.Security.Cryptography.X509Certificates.X509FindType]::FindByThumbprint,
        $Thumbprint,
        $false
    )
    foreach ($oldCertificate in $certificates) {
        try { $Store.Remove($oldCertificate) }
        finally { $oldCertificate.Dispose() }
    }
}

if ($Action -eq "Unregister") {
    # Read the identity from the installed package when possible. If a repair was interrupted
    # and the MSIX was already removed, use the per-user registration record instead.
    if (Test-Path $msixPath -PathType Leaf) {
        $identity = Read-SparsePackageIdentity $msixPath
        $packageName = $identity.Name
    } elseif ($state -and $state.PackageName) {
        $packageName = [string]$state.PackageName
    }

    Get-AppxPackage -Name $packageName | Remove-AppxPackage
    $remaining = Get-AppxPackage -Name $packageName
    if ($remaining) { throw "Windows did not remove the ShadeTube sparse identity package." }

    $store = [System.Security.Cryptography.X509Certificates.X509Store]::new(
        "TrustedPeople",
        [System.Security.Cryptography.X509Certificates.StoreLocation]::CurrentUser
    )
    $store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite)
    try {
        foreach ($thumbprint in $previouslyManagedThumbprints) {
            Remove-ManagedCertificate $store ([string]$thumbprint)
        }
    }
    finally {
        $store.Close()
    }

    if (Test-Path $statePath) { Remove-Item -Path $statePath -Recurse -Force }
    Write-Host "Unregistered $packageName and removed only the per-user certificates trusted by ShadeTube"
    exit 0
}

if ([Environment]::OSVersion.Version.Build -lt 19041) {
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

$identity = Read-SparsePackageIdentity $msixPath
$packageName = $identity.Name
$publisher = $identity.Publisher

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
$addedCertificate = $false
$thumbprint = $certificate.Thumbprint
$wasPreviouslyManaged = $previouslyManagedThumbprints -contains $thumbprint
try {
    $trusted = $store.Certificates.Find(
        [System.Security.Cryptography.X509Certificates.X509FindType]::FindByThumbprint,
        $thumbprint,
        $false
    )
    try {
        if ($trusted.Count -eq 0) {
            # Only the public certificate is trusted, only for this Windows user. No private key is distributed.
            $store.Add($certificate)
            $addedCertificate = $true
        }
    }
    finally {
        foreach ($trustedCertificate in $trusted) { $trustedCertificate.Dispose() }
    }

    try {
        # ForceUpdateFromAnyVersion updates a previous sparse registration in place. The old registration
        # remains installed if deployment of this version fails.
        Add-AppxPackage -Path $msixPath -ExternalLocation $appDir -ForceUpdateFromAnyVersion

        $registered = Get-AppxPackage -Name $packageName
        if (-not $registered) { throw "Windows did not register the ShadeTube sparse identity package." }
        if ($registered.Publisher -ne $publisher) {
            throw "Windows registered the package with an unexpected publisher."
        }
    }
    catch {
        if ($addedCertificate) { $store.Remove($certificate) }
        throw
    }

    # Only certificates added by ShadeTube are tracked and cleaned up. A certificate that was
    # already trusted by the user before installation is never removed by ShadeTube.
    $managedThumbprints = @()
    if ($addedCertificate -or $wasPreviouslyManaged) {
        $managedThumbprints = @($thumbprint)
    }

    foreach ($oldThumbprint in $previouslyManagedThumbprints) {
        if ($oldThumbprint -ne $thumbprint) {
            Remove-ManagedCertificate $store ([string]$oldThumbprint)
        }
    }

    New-Item -Path $statePath -Force | Out-Null
    Set-ItemProperty -Path $statePath -Name PackageName -Value $packageName
    Set-ItemProperty -Path $statePath -Name Publisher -Value $publisher
    if ($managedThumbprints.Count -gt 0) {
        New-ItemProperty -Path $statePath -Name TrustedThumbprints -PropertyType MultiString -Value $managedThumbprints -Force | Out-Null
    } else {
        Remove-ItemProperty -Path $statePath -Name TrustedThumbprints -ErrorAction SilentlyContinue
    }
    Write-Host "Registered $packageName for external location $appDir"
}
finally {
    $store.Close()
    $certificate.Dispose()
}
