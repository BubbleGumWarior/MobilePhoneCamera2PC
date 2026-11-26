# Development stand-in for the real installer (milestone 6).
# Copies BubbleLinkVCam.dll to "C:\Program Files\BubbleLink" and registers it machine-wide,
# which Windows Frame Server needs in order to load the camera. Asks for elevation (UAC).
#
#   .\install.ps1              install / update
#   .\install.ps1 -Uninstall   unregister and remove
param([switch]$Uninstall)
$ErrorActionPreference = "Stop"

$log = Join-Path $env:TEMP "bubblelink-install.log"
$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Remove-Item $log -ErrorAction SilentlyContinue
    $argList = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$PSCommandPath`"")
    if ($Uninstall) { $argList += "-Uninstall" }
    $p = Start-Process powershell.exe -Verb RunAs -ArgumentList $argList -Wait -PassThru
    if (Test-Path $log) { Get-Content $log }
    exit $p.ExitCode
}

function Log($msg) { $msg | Tee-Object -FilePath $log -Append }

$dest = Join-Path $env:ProgramFiles "BubbleLink"
$dll = Join-Path $dest "BubbleLinkVCam.dll"
try {
    if ($Uninstall) {
        if (Test-Path $dll) {
            $p = Start-Process regsvr32.exe -ArgumentList "/s /u `"$dll`"" -Wait -PassThru
            Log "unregister exit code: $($p.ExitCode)"
        }
        Remove-Item -Recurse -Force $dest -ErrorAction SilentlyContinue
        Log "removed $dest"
        exit 0
    }

    $src = Join-Path $PSScriptRoot "build\Release\BubbleLinkVCam.dll"
    if (-not (Test-Path $src)) { throw "Build first: $src not found" }
    New-Item -ItemType Directory -Force $dest | Out-Null
    try { Copy-Item $src $dll -Force }
    catch { throw "Could not replace $dll - close any app using the BubbleLink camera and retry. ($_)" }
    Log "copied DLL to $dll"

    $p = Start-Process regsvr32.exe -ArgumentList "/s `"$dll`"" -Wait -PassThru
    if ($p.ExitCode -ne 0) { throw "regsvr32 failed with exit code $($p.ExitCode)" }
    Log "registered CLSID {1073CFB4-790E-4A97-9389-B6FD0750A4FE}"
    exit 0
}
catch {
    Log "ERROR: $_"
    exit 1
}
