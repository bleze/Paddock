# Builds Release and packs dist/Paddock-<version>-setup.exe with Inno Setup 6.
# Usage: powershell -ExecutionPolicy Bypass -File scripts/build-installer.ps1 [-Preset local-release] [-SkipBuild] [-SourceDir build\bin]
param(
	[string]$Preset = "local-release",
	[switch]$SkipBuild,
	# folder with Paddock.exe and its DLLs; CI builds with Ninja into build\bin
	[string]$SourceDir = ""
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

if (-not $SkipBuild) {
	cmake --preset $Preset
	if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
	cmake --build --preset $Preset
	if ($LASTEXITCODE -ne 0) { throw "build failed" }
}

$version = (Select-String -Path CMakeLists.txt -Pattern '^\s*VERSION\s+(\d+\.\d+\.\d+)' | Select-Object -First 1).Matches[0].Groups[1].Value
$source = if ($SourceDir) { (Resolve-Path $SourceDir).Path } else { Join-Path $root "build\bin\Release" }
if (-not (Test-Path (Join-Path $source "Paddock.exe"))) { throw "Paddock.exe not found in $source" }
if (-not (Test-Path (Join-Path $source "msvcp140.dll"))) { Write-Warning "MSVC runtime DLLs missing next to Paddock.exe; a fresh PC may need the VC++ redistributable" }

$candidates = @(
	"${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
	"$env:ProgramFiles\Inno Setup 6\ISCC.exe",
	"$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
)
$iscc = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { $iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source }
if (-not $iscc) { throw "Inno Setup 6 not found. Install it with: winget install JRSoftware.InnoSetup" }

& $iscc "/DAppVersion=$version" "/DSourceDir=$source" (Join-Path $root "installer\Paddock.iss")
if ($LASTEXITCODE -ne 0) { throw "ISCC failed" }
Write-Host "Installer: $(Join-Path $root "dist\Paddock-$version-setup.exe")"
