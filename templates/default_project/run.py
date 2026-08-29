#!/usr/bin/env python3
"""
SunsetGal project launcher.

Run this project with the engine runtime. Double-click the file, or call
`python run.py` from a terminal. Extra arguments are forwarded to run.exe:

    python run.py                   # run with assets.vpk (auto-mounted)
    python run.py --loose           # read loose files instead of the archive
    python run.py --shot shot.png --frames 75 --novsync   # verification shot

If a `SunsetGal.exe` sits next to this file (bundled by `sunset-gal make`),
it is used. Otherwise run.py looks for the engine runtime in the usual dev
locations. Set the SUNSET_GAL_RUNTIME environment variable to an absolute
path of run.exe to override everything.

项目启动器：双击本文件或执行 `python run.py` 即可用引擎运行本项目；
其余参数会原样透传给 run.exe。若 `sunset-gal make` 时捆绑了 SunsetGal.exe
则优先使用，否则在常见开发路径中查找引擎 run.exe；可用环境变量
SUNSET_GAL_RUNTIME 显式指定 run.exe 的绝对路径。
"""

import os
import subprocess
import sys
from pathlib import Path

_PROJECT = Path(__file__).resolve().parent


def find_runtime() -> "Path | None":
    # 1. Explicit override.
    env = os.environ.get("SUNSET_GAL_RUNTIME")
    if env:
        p = Path(env)
        if p.is_file():
            return p
        print(f"[run.py] SUNSET_GAL_RUNTIME points to a missing file: {env}")
    # 2. Bundled copy (make-time), then the standard dev-tree locations.
    candidates = [
        _PROJECT / "SunsetGal.exe",
        _PROJECT.parent / "build" / "bin" / "run.exe",
        _PROJECT.parent / "build" / "bin" / "Release" / "run.exe",
        _PROJECT / "build" / "bin" / "run.exe",
        _PROJECT / "build" / "bin" / "Release" / "run.exe",
    ]
    for c in candidates:
        if c.is_file():
            return c
    return None


def main() -> int:
    exe = find_runtime()
    if exe is None:
        print(
            "[run.py] engine runtime (run.exe) not found.\n"
            "  Build the engine first, or set SUNSET_GAL_RUNTIME to run.exe.",
            file=sys.stderr,
        )
        return 1
    cmd = [str(exe), str(_PROJECT), *sys.argv[1:]]
    print(f"[run.py] launching: {' '.join(cmd)}")
    return subprocess.call(cmd)


if __name__ == "__main__":
    sys.exit(main())
