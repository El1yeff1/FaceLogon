# FaceLogon 1.3.0 fallback installer.
# Requires an elevated PowerShell. The normal install path is the setup .exe.
# This script never registers a Credential Provider Filter, so password and PIN stay available.

$ErrorActionPreference = 'Stop'

$Product = 'FaceLogon'
$Version = '1.3.0'
$Clsid = '{4E3B5415-FC12-4650-8388-18F321682AC9}'
$CpKey = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$Clsid"
$ComKey = "HKLM:\SOFTWARE\Classes\CLSID\$Clsid"

function Test-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if (-not (Test-Administrator)) {
    throw "Run install.ps1 from an elevated PowerShell (Run as administrator)."
}

$Source = $PSScriptRoot
if (-not (Test-Path (Join-Path $Source 'FaceLogonCredProv.dll'))) {
    $Source = Join-Path $PSScriptRoot 'dist'
}
if (-not (Test-Path (Join-Path $Source 'FaceLogonCredProv.dll'))) {
    throw "FaceLogonCredProv.dll was not found next to this script or in dist. Build first with build.ps1, or pass the folder that contains the binaries by copying this script beside them."
}
foreach ($required in @('FaceLogonCredProv.dll', 'FaceLogonHelper.exe', 'FaceLogonEnroll.exe')) {
    if (-not (Test-Path (Join-Path $Source $required))) {
        throw "Missing $required in $Source"
    }
}

$Dest = Join-Path ${env:ProgramFiles} 'FaceLogon'
New-Item -ItemType Directory -Force -Path $Dest | Out-Null
Copy-Item -Path (Join-Path $Source '*') -Destination $Dest -Recurse -Force

$root = Join-Path $env:ProgramData 'FaceLogon'
foreach ($dir in @($root, (Join-Path $root 'users'), (Join-Path $root 'logs'), (Join-Path $root 'public'))) {
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
}
& icacls $root /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-32-545:(X)' | Out-Null
& icacls (Join-Path $root 'users') /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' | Out-Null
& icacls (Join-Path $root 'logs') /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' | Out-Null
& icacls (Join-Path $root 'public') /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-32-545:(OI)(CI)RX' | Out-Null
& icacls $Dest /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-32-545:(OI)(CI)RX' | Out-Null

$dll = Join-Path $Dest 'FaceLogonCredProv.dll'
& "$env:SystemRoot\System32\regsvr32.exe" /s $dll
if ($LASTEXITCODE -ne 0) {
    throw "regsvr32 failed to register the credential provider (exit $LASTEXITCODE)."
}

New-Item -Path $CpKey -Force | Out-Null
Set-ItemProperty -Path $CpKey -Name '(default)' -Value $Product
New-Item -Path $ComKey -Force | Out-Null
Set-ItemProperty -Path $ComKey -Name '(default)' -Value 'FaceLogon Credential Provider'
New-Item -Path "$ComKey\InprocServer32" -Force | Out-Null
Set-ItemProperty -Path "$ComKey\InprocServer32" -Name '(default)' -Value $dll
Set-ItemProperty -Path "$ComKey\InprocServer32" -Name 'ThreadingModel' -Value 'Apartment'

New-Item -Path 'HKLM:\SOFTWARE\FaceLogon' -Force | Out-Null
if ($null -eq (Get-Item 'HKLM:\SOFTWARE\FaceLogon').GetValue('Enabled', $null)) {
    New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'Enabled' -PropertyType DWord -Value 1 -Force | Out-Null
}
if ($null -eq (Get-Item 'HKLM:\SOFTWARE\FaceLogon').GetValue('ThresholdMilli', $null)) {
    New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'ThresholdMilli' -PropertyType DWord -Value 363 -Force | Out-Null
}
if ($null -eq (Get-Item 'HKLM:\SOFTWARE\FaceLogon').GetValue('TimeoutSec', $null)) {
    New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'TimeoutSec' -PropertyType DWord -Value 12 -Force | Out-Null
}
if ($null -eq (Get-Item 'HKLM:\SOFTWARE\FaceLogon').GetValue('RequireLiveness', $null)) {
    New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'RequireLiveness' -PropertyType DWord -Value 1 -Force | Out-Null
}
if ($null -eq (Get-Item 'HKLM:\SOFTWARE\FaceLogon').GetValue('ScanTimeoutSeconds', $null)) {
    New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'ScanTimeoutSeconds' -PropertyType DWord -Value 10 -Force | Out-Null
}
if ($null -eq (Get-Item 'HKLM:\SOFTWARE\FaceLogon').GetValue('ShowScanAnimation', $null)) {
    New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'ShowScanAnimation' -PropertyType DWord -Value 1 -Force | Out-Null
}
if ($null -eq (Get-Item 'HKLM:\SOFTWARE\FaceLogon').GetValue('CameraIndex', $null)) {
    New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'CameraIndex' -PropertyType DWord -Value 0 -Force | Out-Null
}
New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'InstallDir' -PropertyType String -Value $Dest -Force | Out-Null
New-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'Version' -PropertyType String -Value $Version -Force | Out-Null

$enroll = Join-Path $Dest 'FaceLogonEnroll.exe'
if (Test-Path $enroll) {
    & $enroll --repair-acl
}

$menu = Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\FaceLogon'
New-Item -ItemType Directory -Force -Path $menu | Out-Null
$shell = New-Object -ComObject WScript.Shell
$link = $shell.CreateShortcut((Join-Path $menu 'FaceLogon.lnk'))
$link.TargetPath = $enroll
$link.WorkingDirectory = $Dest
$link.Description = 'Enroll or test FaceLogon'
$link.Save()

$uninstallKey = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon'
New-Item -Path $uninstallKey -Force | Out-Null
$uninstallScript = Join-Path $Dest 'uninstall.ps1'
Set-ItemProperty -Path $uninstallKey -Name 'DisplayName' -Value $Product
Set-ItemProperty -Path $uninstallKey -Name 'DisplayVersion' -Value $Version
Set-ItemProperty -Path $uninstallKey -Name 'Publisher' -Value 'Nuran Eliyev'
Set-ItemProperty -Path $uninstallKey -Name 'InstallLocation' -Value $Dest
Set-ItemProperty -Path $uninstallKey -Name 'DisplayIcon' -Value $enroll
Set-ItemProperty -Path $uninstallKey -Name 'UninstallString' -Value "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$uninstallScript`""
Set-ItemProperty -Path $uninstallKey -Name 'NoModify' -Value 1 -Type DWord
Set-ItemProperty -Path $uninstallKey -Name 'NoRepair' -Value 1 -Type DWord
Set-ItemProperty -Path $uninstallKey -Name 'EstimatedSize' -Value 80000 -Type DWord

Write-Host "FaceLogon $Version installed to $Dest"
Write-Host "Credential Providers key: $CpKey"
Write-Host "Sign out, then open FaceLogon from the Start Menu and enroll this account."
Write-Host "Password and PIN tiles are unchanged."
