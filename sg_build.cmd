@echo off
chcp 65001 >nul
REM Thin wrapper around scripts\sg_build_driver.py — the canonical build
REM entry. Run the driver directly for more control:
REM   python scripts\sg_build_driver.py run|sunset-gal|tests [clean]
REM
REM Usage: sg_build.cmd [<ignored-root>] <target> [clean]
REM   target = run | sunset-gal | tests (default: run)
REM
REM Driver hard-codes the project root, so the legacy %1 ROOT arg (from
REM old host-bridge invocations) is dropped automatically.
setlocal
if /I "%~1"=="run"        goto :ok
if /I "%~1"=="sunset-gal" goto :ok
if /I "%~1"=="tests"      goto :ok
if "%~1"==""              goto :ok
shift
:ok
python "%~dp0scripts\sg_build_driver.py" %*
