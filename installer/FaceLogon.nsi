; FaceLogon 1.3.0 x64 installer.
; Builds the Apps & Features entry and never registers a Credential Provider Filter.

Unicode True
ManifestDPIAware true
SetCompressor zlib

!define FACELOGON_NAME "FaceLogon"
!define FACELOGON_VERSION "1.3.0"
!define FACELOGON_CLSID "{4E3B5415-FC12-4650-8388-18F321682AC9}"
!define FACELOGON_PUBLISHER "FaceLogon"

!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
!include "WinVer.nsh"
!include "FileFunc.nsh"

Name "${FACELOGON_NAME}"
OutFile "..\release\FaceLogon-1.3.0-x64-setup.exe"
InstallDir "$PROGRAMFILES64\FaceLogon"
InstallDirRegKey HKLM "SOFTWARE\FaceLogon" "InstallDir"
RequestExecutionLevel admin
ShowInstDetails show
ShowUninstDetails show

!define MUI_ICON "..\assets\facelogon.ico"
!define MUI_UNICON "..\assets\facelogon.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "FaceLogon ${FACELOGON_VERSION}"
!define MUI_WELCOMEPAGE_TEXT "This installs a Face unlock tile on the Windows sign-in screen for an ordinary RGB webcam.$\r$\n$\r$\nPassword and PIN sign-in stay available. FaceLogon does not register a credential provider filter.$\r$\n$\r$\nAn RGB camera can be fooled by a photograph. Install this only on a computer you trust."

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Open FaceLogon and enroll this account"
!define MUI_FINISHPAGE_RUN_FUNCTION LaunchEnroll
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

VIProductVersion "1.3.0.0"
VIFileVersion "1.3.0.0"
VIAddVersionKey "ProductName" "${FACELOGON_NAME}"
VIAddVersionKey "FileDescription" "FaceLogon Setup"
VIAddVersionKey "FileVersion" "${FACELOGON_VERSION}"
VIAddVersionKey "ProductVersion" "${FACELOGON_VERSION}"
VIAddVersionKey "CompanyName" "${FACELOGON_PUBLISHER}"
VIAddVersionKey "LegalCopyright" "Copyright (c) 2026 Nuran Eliyev"
VIAddVersionKey "InternalName" "FaceLogon-1.3.0-x64-setup.exe"
VIAddVersionKey "OriginalFilename" "FaceLogon-1.3.0-x64-setup.exe"
VIAddVersionKey "Comments" "FaceLogon Windows face unlock installer"

Function .onInit
    SetRegView 64
    SetShellVarContext all
    ${IfNot} ${RunningX64}
        MessageBox MB_OK|MB_ICONSTOP "FaceLogon requires 64-bit Windows."
        Abort
    ${EndIf}
    ${IfNot} ${AtLeastWin10}
        MessageBox MB_OK|MB_ICONSTOP "FaceLogon requires Windows 10 or Windows 11."
        Abort
    ${EndIf}
FunctionEnd

Function un.onInit
    SetRegView 64
    SetShellVarContext all
FunctionEnd

Function LaunchEnroll
    Exec '"$INSTDIR\FaceLogonEnroll.exe"'
FunctionEnd

Section "Install" SecInstall
    SetOutPath "$INSTDIR"
    File "..\dist\FaceLogonHelper.exe"
    File "..\dist\FaceLogonEnroll.exe"
    File "..\dist\*.dll"
    File "..\dist\install.ps1"
    File "..\dist\uninstall.ps1"
    File "..\dist\README.md"
    File "..\dist\LICENSE"
    File "..\dist\NOTICE"
    SetOutPath "$INSTDIR\models"
    File "..\dist\models\*.onnx"
    SetOutPath "$INSTDIR"

    nsExec::ExecToLog 'icacls "$INSTDIR" /inheritance:r /grant:r *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F *S-1-5-32-545:(OI)(CI)RX'
    ReadEnvStr $0 PROGRAMDATA
    CreateDirectory "$0\FaceLogon\users"
    CreateDirectory "$0\FaceLogon\logs"
    CreateDirectory "$0\FaceLogon\public"
    nsExec::ExecToLog 'icacls "%ProgramData%\FaceLogon" /inheritance:r /grant:r *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F *S-1-5-32-545:(X)'
    nsExec::ExecToLog 'icacls "%ProgramData%\FaceLogon\users" /inheritance:r /grant:r *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F'
    nsExec::ExecToLog 'icacls "%ProgramData%\FaceLogon\logs" /inheritance:r /grant:r *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F'
    nsExec::ExecToLog 'icacls "%ProgramData%\FaceLogon\public" /inheritance:r /grant:r *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F *S-1-5-32-545:(OI)(CI)RX'
    nsExec::ExecToLog '"$INSTDIR\FaceLogonEnroll.exe" --repair-acl'

    WriteRegStr HKLM "SOFTWARE\Classes\CLSID\${FACELOGON_CLSID}" "" "FaceLogon Credential Provider"
    WriteRegStr HKLM "SOFTWARE\Classes\CLSID\${FACELOGON_CLSID}\InprocServer32" "" "$INSTDIR\FaceLogonCredProv.dll"
    WriteRegStr HKLM "SOFTWARE\Classes\CLSID\${FACELOGON_CLSID}\InprocServer32" "ThreadingModel" "Apartment"
    WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\${FACELOGON_CLSID}" "" "FaceLogon"

    WriteRegStr HKLM "SOFTWARE\FaceLogon" "InstallDir" "$INSTDIR"
    WriteRegStr HKLM "SOFTWARE\FaceLogon" "Version" "${FACELOGON_VERSION}"
    ReadRegDWORD $R0 HKLM "SOFTWARE\FaceLogon" "Enabled"
IfErrors default_1 preserve_1
default_1:
  WriteRegDWORD HKLM "SOFTWARE\FaceLogon" "Enabled" 1
preserve_1:
    ReadRegDWORD $R0 HKLM "SOFTWARE\FaceLogon" "ThresholdMilli"
IfErrors default_2 preserve_2
default_2:
  WriteRegDWORD HKLM "SOFTWARE\FaceLogon" "ThresholdMilli" 363
preserve_2:
    ReadRegDWORD $R0 HKLM "SOFTWARE\FaceLogon" "TimeoutSec"
IfErrors default_3 preserve_3
default_3:
  WriteRegDWORD HKLM "SOFTWARE\FaceLogon" "TimeoutSec" 12
preserve_3:
    ReadRegDWORD $R0 HKLM "SOFTWARE\FaceLogon" "RequireLiveness"
IfErrors default_4 preserve_4
default_4:
  WriteRegDWORD HKLM "SOFTWARE\FaceLogon" "RequireLiveness" 1
preserve_4:
    ReadRegDWORD $R0 HKLM "SOFTWARE\FaceLogon" "ScanTimeoutSeconds"
IfErrors default_5 preserve_5
default_5:
  WriteRegDWORD HKLM "SOFTWARE\FaceLogon" "ScanTimeoutSeconds" 10
preserve_5:
    ReadRegDWORD $R0 HKLM "SOFTWARE\FaceLogon" "ShowScanAnimation"
IfErrors default_6 preserve_6
default_6:
  WriteRegDWORD HKLM "SOFTWARE\FaceLogon" "ShowScanAnimation" 1
preserve_6:
    ReadRegDWORD $R0 HKLM "SOFTWARE\FaceLogon" "CameraIndex"
IfErrors default_7 preserve_7
default_7:
  WriteRegDWORD HKLM "SOFTWARE\FaceLogon" "CameraIndex" 0
preserve_7:

    ExecWait '"$SYSDIR\regsvr32.exe" /s "$INSTDIR\FaceLogonCredProv.dll"'

    CreateDirectory "$SMPROGRAMS\FaceLogon"
    CreateShortcut "$SMPROGRAMS\FaceLogon\FaceLogon.lnk" "$INSTDIR\FaceLogonEnroll.exe" "" "$INSTDIR\FaceLogonEnroll.exe" 0
    CreateShortcut "$SMPROGRAMS\FaceLogon\Uninstall FaceLogon.lnk" "$INSTDIR\Uninstall.exe"

    WriteUninstaller "$INSTDIR\Uninstall.exe"
    WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "DisplayName" "${FACELOGON_NAME}"
    WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "DisplayVersion" "${FACELOGON_VERSION}"
    WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "Publisher" "${FACELOGON_PUBLISHER}"
    WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "InstallLocation" "$INSTDIR"
    WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "DisplayIcon" "$INSTDIR\FaceLogonEnroll.exe,0"
    WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
    WriteRegDWORD HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "NoModify" 1
    WriteRegDWORD HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "NoRepair" 1
    ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
    WriteRegDWORD HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon" "EstimatedSize" "$0"
SectionEnd

Section "Uninstall"
    nsExec::ExecToLog '"$INSTDIR\FaceLogonEnroll.exe" --purge'
    ExecWait '"$SYSDIR\regsvr32.exe" /s /u "$INSTDIR\FaceLogonCredProv.dll"'

    DeleteRegKey HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\${FACELOGON_CLSID}"
    DeleteRegKey HKLM "SOFTWARE\Classes\CLSID\${FACELOGON_CLSID}"
    DeleteRegKey HKLM "SOFTWARE\FaceLogon"
    DeleteRegKey HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\FaceLogon"

    Delete "$SMPROGRAMS\FaceLogon\FaceLogon.lnk"
    Delete "$SMPROGRAMS\FaceLogon\Uninstall FaceLogon.lnk"
    RMDir "$SMPROGRAMS\FaceLogon"

    RMDir /r "$INSTDIR\models"
    Delete /REBOOTOK "$INSTDIR\FaceLogonCredProv.dll"
    Delete /REBOOTOK "$INSTDIR\FaceLogonHelper.exe"
    Delete /REBOOTOK "$INSTDIR\FaceLogonEnroll.exe"
    Delete /REBOOTOK "$INSTDIR\*.dll"
    Delete /REBOOTOK "$INSTDIR\install.ps1"
    Delete /REBOOTOK "$INSTDIR\uninstall.ps1"
    Delete /REBOOTOK "$INSTDIR\README.md"
    Delete /REBOOTOK "$INSTDIR\LICENSE"
    Delete /REBOOTOK "$INSTDIR\NOTICE"
    Delete /REBOOTOK "$INSTDIR\Uninstall.exe"
    RMDir /REBOOTOK "$INSTDIR"

    ReadEnvStr $0 PROGRAMDATA
    ${If} $0 != ""
        RMDir /r "$0\FaceLogon"
    ${EndIf}

    IfRebootFlag 0 done
    IfSilent done
    MessageBox MB_YESNO|MB_ICONINFORMATION "FaceLogon was removed. Restart Windows to finish deleting files that were still in use?" IDNO done
    Reboot
    done:
SectionEnd
