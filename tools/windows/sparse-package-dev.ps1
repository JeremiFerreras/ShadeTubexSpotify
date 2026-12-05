[CmdletBinding()]
param(
    [ValidateSet("Install", "Uninstall", "Status")]
    [string]$Action = "Install",
    [string]$AppDirectory = "build/Release/bin",
    [string]$PackageName = "ShadeTube.Identity",
    [string]$Publisher = "CN=ShadeTube Developer Testing",
    [string]$PackageVersion = "0.15.0.0",
    [string]$OutputDirectory = "build/identity-dev",
    [switch]$PackageOnly
)

$ErrorActionPreference = "Stop"

# A child powershell.exe started by CMake may have the Certificate provider loaded
# without its Cert: drive mounted. Check the provider first: importing the security
# module unconditionally can fail when its extended type data was already registered.
if ($Action -ne "Status" -and -not (Get-PSDrive -Name Cert -ErrorAction SilentlyContinue)) {
    $certificateProvider = Get-PSProvider | Where-Object { $_.Name -eq "Certificate" } | Select-Object -First 1
    if (-not $certificateProvider) {
        $providerImportError = $null
        try {
            Import-Module Microsoft.PowerShell.Security -ErrorAction Stop
        }
        catch {
            $providerImportError = $_
        }
        $certificateProvider = Get-PSProvider | Where-Object { $_.Name -eq "Certificate" } | Select-Object -First 1
        if (-not $certificateProvider) {
            $detail = if ($providerImportError) { " Import error: $($providerImportError.Exception.Message)" } else { "" }
            throw "The Windows PowerShell Certificate provider is unavailable; cannot create or clean up the sparse-package signing certificate.$detail"
        }
    }
    New-PSDrive -Name Cert -PSProvider $certificateProvider.Name -Root '\' -Scope Script | Out-Null
}
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "../..")).Path
if ([System.IO.Path]::IsPathRooted($OutputDirectory)) {
    $identityOutDir = [System.IO.Path]::GetFullPath($OutputDirectory)
}
else {
    $identityOutDir = [System.IO.Path]::GetFullPath((Join-Path $repoRoot $OutputDirectory))
}
if ([System.IO.Path]::IsPathRooted($AppDirectory)) {
    $appDir = [System.IO.Path]::GetFullPath($AppDirectory)
}
else {
    $appDir = [System.IO.Path]::GetFullPath((Join-Path $repoRoot $AppDirectory))
}
$osBuild = [Environment]::OSVersion.Version.Build

if ($Action -eq "Status") {
    Get-AppxPackage -Name $PackageName | Select-Object Name, PackageFullName, Publisher, Version
    exit 0
}

if ($Action -eq "Uninstall") {
    $packages = @(Get-AppxPackage -Name $PackageName)
    foreach ($package in $packages) {
        Remove-AppxPackage -Package $package.PackageFullName
        Write-Host "Removed $($package.PackageFullName)"
    }
    foreach ($name in @("StoreLogo.png", "Square150x150Logo.png", "Square44x44Logo.png")) {
        $asset = Join-Path $appDir $name
        if (Test-Path $asset) { Remove-Item $asset -Force }
    }
    $thumbFile = Join-Path $identityOutDir "certificate-thumbprint.txt"
    if (Test-Path $thumbFile) {
        $thumb = (Get-Content $thumbFile -Raw).Trim()
        foreach ($store in @("My", "TrustedPeople", "Root")) {
            $matchingCert = Get-ChildItem ("Cert:\CurrentUser\" + $store) | Where-Object Thumbprint -eq $thumb
            if ($matchingCert) { Remove-Item ("Cert:\CurrentUser\" + $store + "\" + $thumb) -Force }
        }
        Remove-Item $thumbFile -Force
    }
    if ($packages.Count -eq 0) { Write-Host "No package registration found for $PackageName." }
    exit 0
}

if ($osBuild -lt 19041) {
    throw "Sparse package external-location support requires Windows 10 build 19041 or later. Current build: $osBuild."
}
if (-not (Test-Path (Join-Path $appDir "ShadeTube.exe") -PathType Leaf)) {
    throw "ShadeTube.exe was not found in '$appDir'. Build ShadeTube first and pass its bin directory."
}
if ($PackageName -notmatch '^[A-Za-z0-9.-]+$') {
    throw "PackageName may contain only letters, digits, dots and hyphens."
}
if ($Publisher -match '[<>&"]') {
    throw "Publisher must be a plain certificate subject such as CN=ShadeTube Developer Testing."
}
if ($PackageVersion -notmatch '^\d+\.\d+\.\d+\.\d+$') {
    throw "PackageVersion must have four numeric components, for example 0.15.0.0."
}

$programFilesX86 = [Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFilesX86)
$sdkRoot = Join-Path $programFilesX86 "Windows Kits/10/bin"
$sdk = Get-ChildItem $sdkRoot -Directory | Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' } |
    Sort-Object { [version]$_.Name } -Descending |
    Where-Object {
        (Test-Path (Join-Path $_.FullName "x64/MakeAppx.exe")) -and
        (Test-Path (Join-Path $_.FullName "x64/SignTool.exe"))
    } | Select-Object -First 1
if (-not $sdk) { throw "Windows SDK MakeAppx.exe and SignTool.exe were not found under '$sdkRoot'." }

$outDir = $identityOutDir
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$packageRoot = Join-Path $outDir "package"
$assetsDir = Join-Path $outDir "assets"
if (Test-Path $packageRoot) { Remove-Item $packageRoot -Recurse -Force }
if (Test-Path $assetsDir) { Remove-Item $assetsDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $packageRoot, $assetsDir | Out-Null
$manifestPath = Join-Path $packageRoot "AppxManifest.xml"
$msixPath = Join-Path $outDir "ShadeTube.Identity.msix"
$thumbprintPath = Join-Path $outDir "certificate-thumbprint.txt"

# The package has no Start-menu entry, but its manifest still needs valid PNG asset files.
Add-Type -AssemblyName System.Drawing
foreach ($asset in @(
    @{ Name = "StoreLogo.png"; Size = 50 },
    @{ Name = "Square150x150Logo.png"; Size = 150 },
    @{ Name = "Square44x44Logo.png"; Size = 44 }
)) {
    $bitmap = New-Object -TypeName System.Drawing.Bitmap -ArgumentList $asset.Size, $asset.Size
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    try {
        $graphics.Clear([System.Drawing.Color]::Transparent)
        $bitmap.Save((Join-Path $assetsDir $asset.Name), [System.Drawing.Imaging.ImageFormat]::Png)
    }
    finally {
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}
# The sparse package manifest resolves its logos from the external install location.
# PackageOnly keeps assets in the build output; the installer later copies them beside ShadeTube.exe.
# The interactive developer path writes them to the supplied external location.
if (-not $PackageOnly) {
    Copy-Item (Join-Path $assetsDir "*.png") -Destination $appDir -Force
}

$manifest = @"
<?xml version="1.0" encoding="utf-8"?>
<Package IgnorableNamespaces="uap uap7 uap10 rescap"
 xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
 xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10"
 xmlns:uap7="http://schemas.microsoft.com/appx/manifest/uap/windows10/7"
 xmlns:uap10="http://schemas.microsoft.com/appx/manifest/uap/windows10/10"
 xmlns:rescap="http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities">
  <Identity Name="$PackageName" Publisher="$Publisher" Version="$PackageVersion" ProcessorArchitecture="neutral" />
  <Properties>
    <DisplayName>ShadeTube</DisplayName>
    <PublisherDisplayName>ShadeTube</PublisherDisplayName>
    <Logo>StoreLogo.png</Logo>
    <uap10:AllowExternalContent>true</uap10:AllowExternalContent>
  </Properties>
  <Resources>
    <Resource Language="en-us" />
  </Resources>
  <Dependencies>
    <TargetDeviceFamily Name="Windows.Desktop" MinVersion="10.0.19041.0" MaxVersionTested="10.0.26100.0" />
  </Dependencies>
  <Capabilities>
    <rescap:Capability Name="runFullTrust" />
    <rescap:Capability Name="unvirtualizedResources" />
    <uap7:Capability Name="globalMediaControl" />
  </Capabilities>
  <Applications>
    <Application Id="ShadeTube" Executable="ShadeTube.exe" uap10:TrustLevel="mediumIL" uap10:RuntimeBehavior="win32App">
      <uap:VisualElements AppListEntry="none" DisplayName="ShadeTube" Description="ShadeTube developer identity package" BackgroundColor="transparent" Square150x150Logo="Square150x150Logo.png" Square44x44Logo="Square44x44Logo.png" />
    </Application>
  </Applications>
</Package>
"@
[System.IO.File]::WriteAllText($manifestPath, $manifest, [System.Text.UTF8Encoding]::new($false))

$cert = $null
if (Test-Path $thumbprintPath) {
    $savedThumbprint = (Get-Content $thumbprintPath -Raw).Trim()
    $cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object {
        $_.Thumbprint -eq $savedThumbprint -and $_.Subject -eq $Publisher -and $_.HasPrivateKey -and $_.NotAfter -gt (Get-Date).AddDays(30)
    } | Select-Object -First 1
}
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type Custom -Subject $Publisher -CertStoreLocation Cert:\CurrentUser\My -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 -KeyUsage DigitalSignature -KeyExportPolicy Exportable -NotAfter (Get-Date).AddYears(2) -TextExtension @("2.5.29.37={text}1.3.6.1.5.5.7.3.3")
}
Set-Content -Path $thumbprintPath -Value $cert.Thumbprint -NoNewline
$cerPath = Join-Path $outDir "ShadeTube.Developer.cer"
Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null

$pfxPath = Join-Path $env:TEMP ("ShadeTube-dev-" + [guid]::NewGuid().ToString("N") + ".pfx")
$pfxPasswordText = [guid]::NewGuid().ToString("N") + "A!"
$pfxPassword = ConvertTo-SecureString $pfxPasswordText -AsPlainText -Force
try {
    Export-PfxCertificate -Cert $cert -FilePath $pfxPath -Password $pfxPassword -Force | Out-Null
    if (Test-Path $msixPath) { Remove-Item $msixPath -Force }

    $makeAppx = Join-Path $sdk.FullName "x64/MakeAppx.exe"
    $signTool = Join-Path $sdk.FullName "x64/SignTool.exe"
    & $makeAppx pack /o /d $packageRoot /nv /p $msixPath
    if ($LASTEXITCODE -ne 0) { throw "MakeAppx failed with exit code $LASTEXITCODE." }

    & $signTool sign /fd SHA256 /f $pfxPath /p $pfxPasswordText $msixPath
    if ($LASTEXITCODE -ne 0) { throw "SignTool signing failed with exit code $LASTEXITCODE." }

    # SignTool's Authenticode policy needs the self-signed developer certificate to be a temporary trust anchor.
    # PackageOnly must not leave a certificate trusted in the runner's current-user stores.
    $rootAdded = $false
    try {
        $rootCert = Get-ChildItem Cert:\CurrentUser\Root | Where-Object Thumbprint -eq $cert.Thumbprint
        if (-not $rootCert) {
            Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\CurrentUser\Root | Out-Null
            $rootAdded = $true
        }
        & $signTool verify /pa /v $msixPath
        if ($LASTEXITCODE -ne 0) { throw "SignTool verification failed with exit code $LASTEXITCODE." }
    }
    finally {
        if ($rootAdded) {
            $temporaryRoot = Get-ChildItem Cert:\CurrentUser\Root | Where-Object Thumbprint -eq $cert.Thumbprint
            if ($temporaryRoot) { Remove-Item ("Cert:\CurrentUser\Root\" + $cert.Thumbprint) -Force }
        }
    }

    if ($PackageOnly) {
        Write-Host "Sparse identity package built and signed: $msixPath"
        Write-Host "Registration was skipped; temporary certificate trust has been removed."
    }
    else {
        # The developer identity is trusted only for this Windows user, never machine-wide.
        $trustedCert = Get-ChildItem Cert:\CurrentUser\TrustedPeople | Where-Object Thumbprint -eq $cert.Thumbprint
        if (-not $trustedCert) {
            Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\CurrentUser\TrustedPeople | Out-Null
        }
        # A developer reinstall may reuse the same package version; update the existing registration.
        Get-AppxPackage -Name $PackageName | Remove-AppxPackage
        Add-AppxPackage -Path $msixPath -ExternalLocation $appDir -ForceUpdateFromAnyVersion
        Write-Host "Developer package identity registered for: $appDir"
        Write-Host "This self-signed identity is for local testing only; it is not suitable for distribution."
    }
}
finally {
    if (Test-Path $pfxPath) { Remove-Item $pfxPath -Force }
}
