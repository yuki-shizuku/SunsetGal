; SunsetGal demo installer
;
; Build (on the developer machine):
;   1. python scripts/package_demo.py      (produces dist\stage\ = clean payload)
;   2. makensis packaging\SunsetGal-installer.nsi
;
; Step 1 whitelists exactly the player payload into dist\stage; this script
; copies that whole folder (no exclusions needed), so the installer matches the
; zip byte-for-byte in content.
;
; Produces dist\SunsetGal-installer.exe — a standard Windows installer that
; drops the self-contained demo under $PROGRAMFILES\SunsetGal\<name>, creates a
; Start Menu + Desktop shortcut to run.exe, and registers an uninstaller.

!define APPNAME "SunsetGal Demo"
!define DEMO_DIR "..\\dist\\stage"

; Keep these in step with sg_project.json (NSIS !define can't parse JSON).
!define DEMO_NAME "test_demo"
!define DEMO_VERSION "1.0.0"

Name "${APPNAME} ${DEMO_VERSION}"
OutFile "dist\SunsetGal-installer.exe"
InstallDir "$PROGRAMFILES64\SunsetGal\${DEMO_NAME}"
RequestExecutionLevel admin

; ---------- installer ----------
InstallDirRegKey HKLM "Software\SunsetGal\${DEMO_NAME}" "InstallDir"

Page directory
Page instfiles

Section "Install"
  SetOutPath "$INSTDIR"
  ; dist\stage is already a clean whitelist of the player payload.
  File /r "${DEMO_DIR}\*.*"

  ; Persist install location.
  WriteRegStr HKLM "Software\SunsetGal\${DEMO_NAME}" "InstallDir" "$INSTDIR"

  ; Uninstaller.
  WriteUninstaller "$INSTDIR\uninstall.exe"

  ; Start Menu + Desktop shortcuts to run.exe.
  CreateDirectory "$SMPROGRAMS\SunsetGal"
  CreateShortcut "$SMPROGRAMS\SunsetGal\${APPNAME}.lnk" "$INSTDIR\run.exe" "" "$INSTDIR\run.exe" 0
  CreateShortcut "$DESKTOP\${APPNAME}.lnk" "$INSTDIR\run.exe" "" "$INSTDIR\run.exe" 0

  ; Add/Remove Programs entry.
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\SunsetGal_${DEMO_NAME}" \
             "DisplayName" "${APPNAME} ${DEMO_VERSION}"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\SunsetGal_${DEMO_NAME}" \
             "UninstallString" "$INSTDIR\uninstall.exe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\SunsetGal_${DEMO_NAME}" \
             "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\SunsetGal_${DEMO_NAME}" \
             "DisplayVersion" "${DEMO_VERSION}"
SectionEnd

; ---------- uninstaller ----------
Section "Uninstall"
  RMDir /r "$INSTDIR"
  Delete "$SMPROGRAMS\SunsetGal\${APPNAME}.lnk"
  Delete "$DESKTOP\${APPNAME}.lnk"
  RMDir "$SMPROGRAMS\SunsetGal"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\SunsetGal_${DEMO_NAME}"
  DeleteRegKey HKLM "Software\SunsetGal\${DEMO_NAME}"
SectionEnd
