# Builds a complete BubbleLink release into .\dist:
#   dist\BubbleLink-Setup-<version>.exe   Windows installer (app + virtual camera + firewall rule)
#   dist\BubbleLink-<version>.apk         Android app (sideloading / direct testing)
#   dist\BubbleLink-<version>.aab         Android App Bundle for Google Play
#   (both signed with the key in android\keystore.properties, if it exists)
#
# Requires: Visual Studio 2022 Build Tools (C++), .NET 8 SDK, Inno Setup 6, Android SDK + JDK 17+.
# Version comes from .\VERSION.
param([switch]$SkipAndroid, [switch]$SkipInstaller)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$version = (Get-Content (Join-Path $root "VERSION") -Raw).Trim()
$dist = Join-Path $root "dist"
Write-Host "== BubbleLink $version" -ForegroundColor Cyan

function Step($name) { Write-Host "`n== $name" -ForegroundColor Cyan }
function Check($what) { if ($LASTEXITCODE) { throw "$what failed (exit $LASTEXITCODE)" } }

if (Test-Path $dist) { Remove-Item -Recurse -Force $dist }
New-Item -ItemType Directory $dist | Out-Null

Step "native (virtual camera + media library)"
& (Join-Path $root "desktop\native\build.ps1") -Config Release
Check "native build"

Step "desktop app (self-contained win-x64)"
$appDir = Join-Path $dist "app"
dotnet publish (Join-Path $root "desktop\BubbleLink.Desktop\BubbleLink.Desktop.csproj") -c Release -r win-x64 `
    --self-contained true -o $appDir -nologo -v q
Check "dotnet publish"
foreach ($f in "BubbleLink.exe", "BubbleLinkNative.dll", "bubblelink.ico") {
    if (-not (Test-Path (Join-Path $appDir $f))) { throw "publish output is missing $f" }
}

if (-not $SkipInstaller) {
    Step "installer"
    $iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
        Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $iscc) { throw "Inno Setup 6 not found (winget install JRSoftware.InnoSetup)" }
    & $iscc /Q "/DAppVersion=$version" "/DAppDir=$appDir" `
        "/DVCamDll=$(Join-Path $root 'desktop\native\build\Release\BubbleLinkVCam.dll')" (Join-Path $root "installer\BubbleLink.iss")
    Check "Inno Setup"
}

if (-not $SkipAndroid) {
    Step "android app"
    if (-not (Test-Path (Join-Path $root "android\keystore.properties"))) {
        Write-Warning "android\keystore.properties not found: the release APK will be unsigned"
    }
    Push-Location (Join-Path $root "android")
    try {
        & .\gradlew.bat assembleRelease bundleRelease --console=plain -q
        Check "gradle assembleRelease"
    } finally { Pop-Location }
    $apk = Get-ChildItem (Join-Path $root "android\app\build\outputs\apk\release") -Filter "*.apk" | Select-Object -First 1
    Copy-Item $apk.FullName (Join-Path $dist "BubbleLink-$version.apk")
    Copy-Item (Join-Path $root "android\app\build\outputs\bundle\release\app-release.aab") (Join-Path $dist "BubbleLink-$version.aab")
}

Step "done"
Get-ChildItem $dist -File | ForEach-Object {
    $hash = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.Substring(0, 16).ToLower()
    "{0,-32} {1,8:N1} MB  sha256 {2}..." -f $_.Name, ($_.Length / 1MB), $hash
}
