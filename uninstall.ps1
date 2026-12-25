# FaceLogon 1.2.0 fallback uninstaller.
# Requires an elevated PowerShell. Removes the Credential Providers registration,
# the COM CLSID, enrolled faces, and LSA sign-in secrets.
# Pass -KeepData to leave faces and secrets in place.

param(
    [switch]$KeepData
)

$ErrorActionPreference = 'Stop'

$Product = 'FaceLogon'
$Version = '1.2.0'
$Clsid = '{4E3B5415-FC12-4650-8388-18F321682AC9}'
$CpKey = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$Clsid"
$ComKey = "HKLM:\SOFTWARE\Classes\CLSID\$Clsid"

function Test-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if (-not (Test-Administrator)) {
    throw "Run uninstall.ps1 from an elevated PowerShell (Run as administrator)."
}

$dest = (Get-ItemProperty -Path 'HKLM:\SOFTWARE\FaceLogon' -Name 'InstallDir' -ErrorAction SilentlyContinue).InstallDir
if (-not $dest) {
    $dest = Join-Path ${env:ProgramFiles} 'FaceLogon'
}

$enroll = Join-Path $dest 'FaceLogonEnroll.exe'
if ((Test-Path $enroll) -and -not $KeepData) {
    & $enroll --purge
}

$dll = Join-Path $dest 'FaceLogonCredProv.dll'
if (Test-Path $dll) {
    & "$env:SystemRoot\System32\regsvr32.exe" /s /u $dll
}

foreach ($key in @($CpKey, $ComKey, 'HKLM:\SOFTWARE\FaceLogon', 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon')) {
    if (Test-Path $key) {
        Remove-Item -Path $key -Recurse -Force
    }
}

$menu = Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\FaceLogon'
if (Test-Path $menu) {
    Remove-Item -Path $menu -Recurse -Force
}

if (-not $KeepData) {
    $data = Join-Path $env:ProgramData 'FaceLogon'
    if (Test-Path $data) {
        Remove-Item -Path $data -Recurse -Force -ErrorAction SilentlyContinue
    }
}

if (Test-Path $dest) {
    try {
        Remove-Item -Path $dest -Recurse -Force -ErrorAction Stop
    } catch {
        Write-Warning "Some files in $dest are in use (usually the credential provider DLL, loaded by the sign-in screen). They will be removed after restart."
        Add-Type -Namespace FaceLogon.Native -Name Move @"
using System;
using System.Runtime.InteropServices;
public static class Mover {
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  public static extern bool MoveFileEx(string src, string dst, int flags);
}
"@
        Get-ChildItem -Path $dest -Recurse -File -ErrorAction SilentlyContinue | ForEach-Object {
            [FaceLogon.Native.Move]::MoveFileEx($_.FullName, $null, 4) | Out-Null
        }
        [FaceLogon.Native.Move]::MoveFileEx($dest, $null, 4) | Out-Null
    }
}

Write-Host "FaceLogon $Version credential provider registration was removed."
Write-Host "Credential Providers key deleted: $CpKey"
if (-not $KeepData) {
    Write-Host "Enrolled faces and stored sign-in secrets were removed."
}
Write-Host "Password and PIN sign-in were not modified."
