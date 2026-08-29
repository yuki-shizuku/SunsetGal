#!/usr/bin/env python3
"""Bundle a self-contained CPython 3.10 runtime next to the engine.

Copies python310.dll + a curated Lib/ from the developer's Python 3.10 install
into <repo>/runtime/python/. The shipped game then needs NO host Python install:
the engine boot loader (runtime/src/main.cpp) searches <exedir>/python/ first and
sets PYTHONHOME to it.

This is the "prepare the DLL / Python 3.10+ compatibility" step: the engine always
links the exact python310.dll it was built against, but the bundle makes that DLL
+ its stdlib travel with the game so end users don't need Python installed.

Usage:
    python bundle_python.py [--src C:\path\to\Python310] [--out runtime/python]
"""
import argparse
import os
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_source():
    # 1) explicit env overrides
    for env in ("SG_PY_SRC", "PYTHONHOME"):
        p = os.environ.get(env)
        if p and os.path.exists(os.path.join(p, "python310.dll")):
            return p
    # 2) Windows py launcher (finds any installed 3.10+; we only accept 3.10 dll)
    for ver in ("3.10", "3.11", "3.12", "3.13", "-3"):
        try:
            out = subprocess.check_output(
                ["py", ver, "-c", "import sys;print(sys.prefix)"],
                stderr=subprocess.DEVNULL, text=True)
            p = out.strip()
            if os.path.exists(os.path.join(p, "python310.dll")):
                return p
        except Exception:
            pass
    # 3) common LocalAppData Python roots
    base = os.path.expandvars(r"%LOCALAPPDATA%\Programs\Python")
    if os.path.isdir(base):
        for name in sorted(os.listdir(base)):
            if name.lower().startswith("python3"):
                cand = os.path.join(base, name)
                if os.path.exists(os.path.join(cand, "python310.dll")):
                    return cand
    # 4) explicit dev fallback
    dev = r"C:\Users\DELL\AppData\Local\Programs\Python\Python310"
    if os.path.exists(os.path.join(dev, "python310.dll")):
        return dev
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=None, help="Python 3.10 install dir")
    ap.add_argument("--out", default=os.path.join(REPO, "runtime", "python"),
                    help="output bundle dir (default: runtime/python)")
    args = ap.parse_args()

    src = args.src or find_source()
    if not src:
        print("ERROR: could not locate a Python 3.10 install containing python310.dll")
        print("       pass --src C:\\path\\to\\Python310 explicitly.")
        sys.exit(1)

    out = args.out
    os.makedirs(out, exist_ok=True)

    # Core DLL (the exact one we link against).
    shutil.copy2(os.path.join(src, "python310.dll"),
                 os.path.join(out, "python310.dll"))
    print("copied python310.dll")

    # Standard library. Copy the full Lib/ but drop tests/pycache to keep it lean.
    lib_src = os.path.join(src, "Lib")
    lib_out = os.path.join(out, "Lib")
    if os.path.isdir(lib_src):
        if os.path.isdir(lib_out):
            shutil.rmtree(lib_out)
        shutil.copytree(
            lib_src, lib_out,
            ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "test", "tests", "site-packages"),
        )
        print("copied Lib/ (stdlib)")
    else:
        print("WARN: no Lib/ in source; the stdlib will be missing")

    # Sanity checks.
    assert os.path.exists(os.path.join(out, "python310.dll")), "dll missing"
    assert os.path.exists(os.path.join(out, "Lib", "os.py")), "stdlib missing"
    total = sum(
        os.path.getsize(os.path.join(dp, f))
        for dp, _, fs in os.walk(out) for f in fs
    )
    print("OK -> %s  (%.1f MB)" % (out, total / 1e6))


if __name__ == "__main__":
    main()
