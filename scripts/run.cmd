@echo off
REM run.cmd - Windows shim for launching the built runtime against a project.
REM
REM Usage:
REM   scripts\run.cmd [project_dir] [run.exe args...]
REM
REM Examples (the sample lives outside this repo at ..\SunsetGal-code_example):
REM   scripts\run.cmd ..\SunsetGal-code_example
REM   scripts\run.cmd ..\SunsetGal-code_example --shot out.png --frames 75 --novsync
REM
REM Resolves the runtime relative to the repo root so you never have to type
REM the raw .\build\bin\run.exe path. Pure ASCII to avoid codepage issues.
setlocal
set "SCRIPT_DIR=%~dp0"
REM run.exe is deployed to <ROOT>\bin by scripts\sg_build_driver.py.
set "RUN_EXE=%SCRIPT_DIR%..\bin\run.exe"
if not exist "%RUN_EXE%" (
    echo [run.cmd] runtime not found: "%RUN_EXE%"
    echo [run.cmd] build it first with:  python scripts\sg_build_driver.py run
    exit /b 1
)
"%RUN_EXE%" %*
exit /b %ERRORLEVEL%
