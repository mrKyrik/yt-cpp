param(
    [switch]$RemoveData
)

$ErrorActionPreference = "Stop"

$AppDir = Join-Path $env:LOCALAPPDATA "yt-cpp"
$InstallDir = Join-Path $AppDir "bin"

if (Test-Path $InstallDir) {
    Remove-Item $InstallDir -Recurse -Force
    Write-Host "Removed $InstallDir" -ForegroundColor Green
}

$UserPath = [Environment]::GetEnvironmentVariable("Path", "User")
if ($UserPath) {
    $NewParts = $UserPath -split ";" | Where-Object { $_ -ne "" -and $_ -ne $InstallDir }
    [Environment]::SetEnvironmentVariable("Path", ($NewParts -join ";"), "User")
    Write-Host "Cleaned $InstallDir from User PATH." -ForegroundColor Green
}

if ($RemoveData -and (Test-Path $AppDir)) {
    Remove-Item $AppDir -Recurse -Force
    Write-Host "Removed saved cookies/profile data at $AppDir" -ForegroundColor Green
}

Write-Host "yt-cpp has been uninstalled." -ForegroundColor Cyan
