#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Installs MediaTek MT6789 Hardware Video Codec (MtkVcodec.sys 0.1.0.6 + MtkVcodecMft.dll)
  for itel VistaTab 30 Pro (P13001L, ACPI\SANI0010, Windows 11 ARM64).
#>
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

Write-Host "=== [1/4] Installing MtkVcodec KMDF Driver (ACPI\SANI0010) ===" -ForegroundColor Cyan
& pnputil.exe /add-driver "$root\driver\MtkVcodec.inf" /install
if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 259 -and $LASTEXITCODE -ne 3010) {
  throw "pnputil /add-driver failed with exit code $LASTEXITCODE"
}

Write-Host "=== [2/4] Installing & Registering MtkVcodecMft.dll ===" -ForegroundColor Cyan
Copy-Item "$root\mft\MtkVcodecMft.dll" "$env:SystemRoot\System32\MtkVcodecMft.dll" -Force
& regsvr32.exe /s "$env:SystemRoot\System32\MtkVcodecMft.dll"
if ($LASTEXITCODE -ne 0) {
  throw "regsvr32 MtkVcodecMft.dll failed with exit code $LASTEXITCODE"
}

Write-Host "=== [3/4] Installing mtkvcodecstat.exe CLI ===" -ForegroundColor Cyan
Copy-Item "$root\tools\mtkvcodecstat.exe" "$env:SystemRoot\System32\mtkvcodecstat.exe" -Force

Write-Host "=== [4/4] Verifying Device & Hardware Status ===" -ForegroundColor Cyan
& pnputil.exe /enum-devices /instanceid "ACPI\SANI0010\0"
& "$env:SystemRoot\System32\mtkvcodecstat.exe"
if ($LASTEXITCODE -ne 0) {
  throw "mtkvcodecstat verification failed with exit code $LASTEXITCODE"
}
Write-Host "=== MT6789 Hardware Video Codec installed & verified! ===" -ForegroundColor Green
