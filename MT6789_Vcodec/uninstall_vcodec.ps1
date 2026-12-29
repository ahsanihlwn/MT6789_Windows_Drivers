#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Cleanly uninstalls MediaTek MT6789 Hardware Video Codec (MtkVcodecMft.dll + MtkVcodec.sys)
  without touching GPU, Battery, or any other device driver.
#>
$ErrorActionPreference = 'Stop'

Write-Host "=== [1/3] Unregistering & Removing MtkVcodecMft.dll ===" -ForegroundColor Cyan
$mftPath = "$env:SystemRoot\System32\MtkVcodecMft.dll"
if (Test-Path $mftPath) {
  & regsvr32.exe /u /s $mftPath
  Remove-Item $mftPath -Force -ErrorAction SilentlyContinue
}
$cliPath = "$env:SystemRoot\System32\mtkvcodecstat.exe"
if (Test-Path $cliPath) {
  Remove-Item $cliPath -Force -ErrorAction SilentlyContinue
}

Write-Host "=== [2/3] Removing MtkVcodec.inf Driver Packages ===" -ForegroundColor Cyan
$pnp = & pnputil.exe /enum-drivers
$oemList = @()
$curOem = $null
foreach ($line in $pnp) {
  if ($line -match 'Published Name:\s+(oem\d+\.inf)') {
    $curOem = $matches[1]
  } elseif ($line -match 'Original Name:\s+mtkvcodec\.inf' -and $curOem) {
    $oemList += $curOem
    $curOem = $null
  }
}
foreach ($oem in $oemList) {
  Write-Host "Removing $oem (mtkvcodec.inf)..."
  & pnputil.exe /delete-driver $oem /uninstall /force
}

Write-Host "=== [3/3] Checking PnP Problem Devices ===" -ForegroundColor Cyan
& pnputil.exe /enum-devices /problem
Write-Host "=== MtkVcodec uninstalled cleanly. ===" -ForegroundColor Green
