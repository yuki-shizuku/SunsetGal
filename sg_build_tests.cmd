@echo off
chcp 65001 >nul
REM Thin wrapper around scripts\sg_build_driver.py — the canonical test
REM entry. Run the driver directly for full control:
REM   python scripts\sg_build_driver.py tests [clean]
REM
REM Usage: sg_build_tests.cmd [<ignored-root>] [clean]
REM
REM Driver hard-codes the project root, so a legacy %1 ROOT arg is dropped.
setlocal
if /I "%~1"=="clean" goto :ok
if "%~1"==""         goto :ok
if /I "%~1"=="run"   goto :ok
if /I "%~1"=="sunset-gal" goto :ok
shift
:ok
python "%~dp0scripts\sg_build_driver.py" tests %*
