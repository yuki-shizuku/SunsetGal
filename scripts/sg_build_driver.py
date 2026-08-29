import os
import sys
import shutil
import stat
import subprocess

# Self-contained build driver for SunsetGal.
#
# Why this script exists (and why you can run it DIRECTLY, no helper needed):
#   * The project source lives in a CJK path (D:\项目\SunsetGal). CMake's
#     FetchContent spawns "cmd /C cd <build>/_deps" for dependency downloads,
#     and a CJK *build* dir mangles that under the GBK console codepage. We
#     therefore build into a PURE-ASCII dir (D:\SGbuild).
#   * We invoke cmake via subprocess (CreateProcessW -> UTF-16 paths), so no
#     cmd.exe /C path-mangling occurs and the MSVC compiler gets correct paths.
#   * All MSVC / Windows SDK / Python env vars are set inside build_env(), so
#     you do NOT need a "Developer Command Prompt" and you do NOT need the
#     local command API. Just run this from any Windows terminal.
#
# Usage:
#   python scripts/sg_build_driver.py run                 # build run.exe + deploy
#   python scripts/sg_build_driver.py run clean           # wipe D:\SGbuild first
#   python scripts/sg_build_driver.py sunset-gal          # build the CLI tool
#   python scripts/sg_build_driver.py tests               # (removed: C++ suite gone)
#   python scripts/sg_build_driver.py tests clean         # (removed: C++ suite gone)
#
# Deploys run.exe / python310.dll / sunset-gal.exe to <ROOT>\bin and to
# ..\SunsetGal-code_example (the folder the user double-clicks).

ROOT = r"D:\项目\SunsetGal"
BUILD = r"D:\SGbuild"

VS = r"D:\VS_C++"
V = "14.51.36231"
MSVC = os.path.join(VS, "VC", "Tools", "MSVC", V)
BIN = os.path.join(MSVC, "bin", "Hostx64", "x64")
SDK = r"D:\Windows Kits\10"
SDKINC = os.path.join(SDK, "Include", "10.0.26100.0")
SDKLIB = os.path.join(SDK, "Lib", "10.0.26100.0")
SDKBIN = os.path.join(SDK, "bin", "10.0.26100.0", "x64")
PY = r"C:\Users\DELL\AppData\Local\Programs\Python\Python310"
SCRIPTS = os.path.join(PY, "Scripts")
CMAKEDIR = os.path.join(PY, "Lib", "site-packages", "cmake", "data", "bin")

cmake = os.path.join(CMAKEDIR, "cmake.exe")


def build_env():
    env = os.environ.copy()
    env["PATH"] = (
        BIN + ";" + SDKBIN + ";" + SCRIPTS + ";" + PY + ";" + env.get("PATH", "")
    )
    env["INCLUDE"] = ";".join([
        os.path.join(MSVC, "include"),
        os.path.join(SDKINC, "ucrt"),
        os.path.join(SDKINC, "um"),
        os.path.join(SDKINC, "shared"),
        os.path.join(SDKINC, "winrt"),
    ])
    env["LIB"] = ";".join([
        os.path.join(MSVC, "lib", "x64"),
        os.path.join(SDKLIB, "ucrt", "x64"),
        os.path.join(SDKLIB, "um", "x64"),
    ])
    env["LIBPATH"] = env["LIB"]
    # Use the already-fetched FetchContent sources; never hit the network to
    # update them. The sandbox/build host may have no GitHub access, and a
    # clone/update attempt fails the whole configure step.
    env["FETCHCONTENT_UPDATES_DISCONNECTED"] = "ON"
    return env


def _on_ro(func, p, exc_info):
    # FetchContent checks out git repos into _deps/*/.git with read-only files;
    # plain rmtree fails on Windows (WinError 5). Clear the RO bit and retry.
    try:
        if not os.access(p, os.W_OK):
            os.chmod(p, stat.S_IWUSR)
            func(p)
    except OSError:
        pass


def _cache_tests_on():
    """Return True/False if SG_BUILD_TESTS is set in the existing cache, else None."""
    cache = os.path.join(BUILD, "CMakeCache.txt")
    if not os.path.isfile(cache):
        return None
    try:
        with open(cache, encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("SG_BUILD_TESTS:"):
                    return line.split("=", 1)[1].strip().upper() == "ON"
    except OSError:
        return None
    return None


def _run_tee(cmd, env, log_path):
    """Run a command, streaming output live AND writing it to log_path.

    Returns the process return code.
    """
    log_dir = os.path.dirname(log_path)
    if log_dir:
        os.makedirs(log_dir, exist_ok=True)
    with open(log_path, "w", encoding="utf-8") as log:
        # Read ninja/cmake output as UTF-8 with replacement: under the GBK
        # (936) console codepage, MSVC/ninja emit Chinese bytes that are not
        # valid UTF-8 and would otherwise raise UnicodeDecodeError and abort
        # the whole driver mid-build. Replacement keeps the build alive and
        # the log readable.
        proc = subprocess.Popen(
            cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            encoding="utf-8", errors="replace", bufsize=1,
        )
        assert proc.stdout is not None
        for line in proc.stdout:
            sys.stdout.write(line)
            log.write(line)
        proc.stdout.close()
        return proc.wait()


def main():
    # Make stdout/stderr tolerant of any non-UTF-8 bytes MSVC/ninja emit under
    # the GBK (936) console codepage. The subprocess is read as UTF-8 with
    # errors="replace", so a bad byte becomes U+FFFD; writing that back to a
    # GBK console raises UnicodeEncodeError and aborts the entire build. Pinning
    # the stream to UTF-8/errors="replace" keeps the build alive and the live
    # log intact (the on-disk log is already UTF-8).
    for _s in (sys.stdout, sys.stderr):
        try:
            _s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    mode = sys.argv[1] if len(sys.argv) > 1 else "run"
    clean = len(sys.argv) > 2 and sys.argv[2] == "clean"

    # Headless UI regression against the DEPLOYED demo (no build needed).
    # Drives run.exe --auto-quick-save / --start-mode save|load / --pause
    # with --shot and asserts real artifacts (slot thumbnail, grid/pause
    # frames, archive health). See scripts/sg_verify_ui.py.
    if mode == "verify-ui":
        script = os.path.join(ROOT, "scripts", "sg_verify_ui.py")
        r = subprocess.run([sys.executable, script])
        print("VERIFY_UI_DONE_OK" if r.returncode == 0 else "VERIFY_UI_FAILED")
        sys.exit(0 if r.returncode == 0 else 1)

    # Map the requested mode to a cmake target + whether Catch2 is needed.
    # The C++ Catch2 suite (tests/cpp) was removed from the repository, so the
    # `tests` mode fails loudly with a clear message instead of a cryptic
    # cmake "target not found" error.
    if mode == "tests":
        print("C++ unit tests (tests/cpp) have been removed from the repository.")
        print("Use 'run' to build the engine/runtime, or 'sunset-gal' for the CLI.")
        sys.exit(2)
    if mode == "run":
        target, tests_on = "run", False
    elif mode == "sunset-gal":
        target, tests_on = "sunset-gal", False
    else:
        target, tests_on = mode, False

    if clean and os.path.isdir(BUILD):
        print("=== CLEAN", BUILD, "===")
        shutil.rmtree(BUILD, onerror=_on_ro)

    env = build_env()

    # Only reconfigure when needed: first build (no cache), a forced clean,
    # or when the cached SG_BUILD_TESTS switch disagrees with what we want.
    cached = _cache_tests_on()
    need_cfg = (cached is None) or (cached != tests_on)
    if need_cfg:
        print("=== CONFIGURE (SG_BUILD_TESTS=%s) ==="
              % ("ON" if tests_on else "OFF"))
        rc = _run_tee(
            [cmake, "-S", ROOT, "-B", BUILD,
             "-DCMAKE_BUILD_TYPE=Release",
             "-DSG_BUILD_TESTS=%s" % ("ON" if tests_on else "OFF"),
             "-G", "Ninja"],
            env, os.path.join(BUILD, "configure.log"),
        )
        if rc != 0:
            print("CONFIG_FAILED -> see", os.path.join(BUILD, "configure.log"))
            sys.exit(1)
    else:
        print("=== SKIP configure (cache up to date) ===")

    print("=== BUILD", target, "===")
    rc = _run_tee(
        [cmake, "--build", BUILD, "--target", target, "--config", "Release"],
        env, os.path.join(BUILD, "ninja_full.log"),
    )
    if rc != 0:
        print("BUILD_FAILED -> see", os.path.join(BUILD, "ninja_full.log"))
        sys.exit(1)

    if target == "sg_tests":
        print("=== RUN sg_tests ===")
        # Run the test host against the engine's OWN self-contained Python
        # bundle (clean, curated Lib + ABI-matched python310.dll) instead of
        # the dev machine's Python install. A dev install's site-packages can
        # carry editable-install .pth files (e.g. pysynth) that crash any
        # embedded Py_Initialize with "SRE module mismatch". The bundle is
        # exactly what run.exe ships with, so this keeps the test host faithful
        # to the real runtime and immune to host-environment drift.
        bundle = os.path.join(ROOT, "runtime", "python")
        if os.path.isdir(bundle):
            dll_src = os.path.join(bundle, "python310.dll")
            if os.path.exists(dll_src):
                shutil.copy(dll_src, os.path.join(BUILD, "bin", "python310.dll"))
            env = env.copy()
            # PYTHONHOME points the interpreter at the clean, curated Lib, and
            # prepending the bundle dir to PATH makes the loader pick the
            # bundle's own python310.dll (home == bundle) so the embedded
            # interpreter never consults the dev machine's polluted site-packages.
            env["PYTHONHOME"] = bundle
            env["PATH"] = bundle + ";" + env.get("PATH", "")
        exe = os.path.join(BUILD, "bin", "sg_tests.exe")
        r = subprocess.run([exe], env=env)
        print("TESTS_DONE_OK" if r.returncode == 0 else "TESTS_FAILED")
        sys.exit(0 if r.returncode == 0 else 1)

    # Deploy runnable artifacts next to the engine and the demo project.
    binout = os.path.join(ROOT, "bin")
    os.makedirs(binout, exist_ok=True)
    artifacts = ("run.exe", "python310.dll", "sunset-gal.exe")
    for f in artifacts:
        src = os.path.join(BUILD, "bin", f)
        if os.path.exists(src):
            shutil.copy(src, os.path.join(binout, f))
            print("copied", f, "->", binout)

    demo = os.path.join(ROOT, "..", "SunsetGal-code_example")
    if os.path.isdir(demo):
        for f in artifacts:
            src = os.path.join(binout, f)
            if os.path.exists(src):
                shutil.copy(src, os.path.join(demo, f))
        # sunset-gal.exe is copied above as a plain file; run.exe also ships
        # under the friendly name SunsetGal.exe for the demo folder.
        sg = os.path.join(binout, "run.exe")
        if os.path.exists(sg):
            shutil.copy(sg, os.path.join(demo, "SunsetGal.exe"))
        print("DEPLOYED_TO_DEMO", demo)

    # Deploy the self-contained python/ bundle (dll + Lib/) next to run.exe so
    # the engine boots without any host Python install.
    bundle = os.path.join(ROOT, "runtime", "python")
    if os.path.isdir(bundle):
        for dest in (binout, demo):
            dst = os.path.join(dest, "python")
            if os.path.isdir(dst):
                shutil.rmtree(dst)
            shutil.copytree(bundle, dst)
            print("copied python/ bundle ->", dst)
    else:
        print("SKIP bundle: run scripts/bundle_python.py first")

    print("BUILD_DONE_OK")


if __name__ == "__main__":
    main()
