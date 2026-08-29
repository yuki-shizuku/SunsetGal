@echo off
REM build.cmd - Windows shim for scripts/build.ps1.
REM
REM Forwards all arguments to the PowerShell script. Prefers PowerShell 7+
REM (pwsh) when installed, otherwise falls back to the preinstalled
REM Windows PowerShell 5.1 (powershell). The same build.ps1 body runs on
REM both engines.
REM
REM This file is intentionally pure ASCII to avoid codepage issues
REM on non-UTF-8 Windows consoles.
setlocal
set "SCRIPT_DIR=%~dp0"
where pwsh.exe >nul 2>nul
if %ERRORLEVEL%==0 (
    pwsh -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT_DIR%build.ps1" %*
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT_DIR%build.ps1" %*
)
exit /b %ERRORLEVEL%
