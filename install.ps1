$ErrorActionPreference = "Stop"

$Repo = "mrKyrik/yt-cpp"
$InstallDir = Join-Path $env:LOCALAPPDATA "yt-cpp\bin"
$ExePath = Join-Path $InstallDir "yt-cpp.exe"

Write-Host "Installing yt-cpp from https://github.com/$Repo ..." -ForegroundColor Cyan

$Headers = @{
    "User-Agent" = "yt-cpp-installer"
    "Accept"     = "application/vnd.github+json"
}

$Release = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers $Headers
$Tag = $Release.tag_name
$ExeAsset = $Release.assets | Where-Object { $_.name -eq "yt-cpp.exe" } | Select-Object -First 1
$SumAsset = $Release.assets | Where-Object { $_.name -eq "SHA256SUMS.txt" } | Select-Object -First 1

if (-not $ExeAsset) {
    throw "Latest release ($Tag) does not contain a yt-cpp.exe asset."
}

New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
$TmpExe = "$ExePath.tmp"
$TmpSum = "$ExePath.sha256"

Write-Host "Downloading yt-cpp $Tag ..." -ForegroundColor Cyan
Invoke-WebRequest -Uri $ExeAsset.browser_download_url -OutFile $TmpExe -UseBasicParsing

if ($SumAsset) {
    Invoke-WebRequest -Uri $SumAsset.browser_download_url -OutFile $TmpSum -UseBasicParsing
    $Line = Get-Content $TmpSum | Where-Object { $_ -match "yt-cpp\.exe" } | Select-Object -First 1
    if ($Line) {
        $Expected = ($Line -split "\s+")[0].ToLower()
        $Actual = (Get-FileHash $TmpExe -Algorithm SHA256).Hash.ToLower()
        if ($Actual -ne $Expected) {
            Remove-Item $TmpExe, $TmpSum -Force -ErrorAction SilentlyContinue
            throw "SHA-256 verification failed! Expected $Expected, got $Actual"
        }
        Write-Host "SHA-256 verified." -ForegroundColor Green
    }
    Remove-Item $TmpSum -Force -ErrorAction SilentlyContinue
}

if (Test-Path $ExePath) {
    Move-Item $ExePath "$ExePath.old" -Force -ErrorAction SilentlyContinue
}
Move-Item $TmpExe $ExePath -Force
Remove-Item "$ExePath.old" -Force -ErrorAction SilentlyContinue

# Add install directory to the current user's PATH if missing.
$UserPath = [Environment]::GetEnvironmentVariable("Path", "User")
$Parts = @()
if ($UserPath) { $Parts = $UserPath -split ";" | Where-Object { $_ -ne "" } }
if (-not ($Parts -contains $InstallDir)) {
    $NewPath = (@($Parts) + $InstallDir) -join ";"
    [Environment]::SetEnvironmentVariable("Path", $NewPath, "User")
    $env:Path = "$env:Path;$InstallDir"
    Write-Host "Added $InstallDir to your User PATH." -ForegroundColor Green
}

Write-Host "`nyt-cpp $Tag installed to $ExePath" -ForegroundColor Green
Write-Host "Open a new terminal and run: yt-cpp -h  or  yt-cpp -v" -ForegroundColor White

# Quick dependency check.
Write-Host "`nDependency check:" -ForegroundColor Cyan
if (Get-Command python -ErrorAction SilentlyContinue) {
    Write-Host "  [OK]      python" -ForegroundColor Green
} else {
    Write-Host "  [MISSING] python -> winget install Python.Python.3.12" -ForegroundColor Yellow
}
if (Get-Command python -ErrorAction SilentlyContinue) {
    & python -m yt_dlp --version 2>$null | Out-Null
    if ($LASTEXITCODE -eq 0) {
        Write-Host "  [OK]      yt-dlp" -ForegroundColor Green
    } else {
        Write-Host "  [MISSING] yt-dlp -> pip install -U yt-dlp" -ForegroundColor Yellow
    }
}
if (Get-Command ffmpeg -ErrorAction SilentlyContinue) {
    Write-Host "  [OK]      ffmpeg" -ForegroundColor Green
} else {
    Write-Host "  [MISSING] ffmpeg -> winget install Gyan.FFmpeg" -ForegroundColor Yellow
}
