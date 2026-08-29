#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Core SunsetGal project packager — lightweight Python tooling.

Implements the tech-stack packaging policy (docs/TECH_STACK.md):
  * Author code is multi-file `.py`; at package time every author `.py` is
    *compiled* (never executed) to bytecode and packed into a single loadable
    `game.pyd` (zipimport container). The project's Python is never run during
    create/package — only compiled.
  * Art assets are packed into a single `assets.rpa` (SunsetGal "SGRP"
    format: XOR-obfuscated, engine-native readable).
  * Optional `--zip` produces a clean distributable (excludes plaintext author
    `.py` and loose `assets/`, keeps `game.pyd` + `assets.rpa`).

This module is the reusable backend for both:
  * `sunset-gal package <project>`  (CLI; in-place, keeps author source)
  * `scripts/package_demo.py`        (demo distribution; uses --clean on a stage copy)

Run standalone:
    python scripts/package_project.py <project_dir> [--zip name] [--clean]
`--clean` removes plaintext author `.py` and loose `assets/` after packing
(used by the demo distributor on a copy; do NOT use on your only source).
"""
from __future__ import annotations

import json
import os
import py_compile
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path

import importlib._bootstrap_external as _be


# ---------------------------------------------------------------------------
# Author code (.py) -> game.pyd (zipimport container of compiled bytecode)
# ---------------------------------------------------------------------------
# Directories that are NOT author code (engine bundle / assets / dev scratch).
_EXCLUDE_DIRS = {
    "python", "assets", "save", "Lib", "build", "dist",
    ".git", ".workbuddy", "__pycache__", ".trae",
}
_EXCLUDE_FILES = {"run.py", "sg.pyi", "sg_project.json", "README.md"}
_EXCLUDE_SUFFIXES = {".pyi", ".json", ".md", ".log", ".txt"}


def _collect_author_py(root: Path) -> list[Path]:
    """Return author `.py` files (relative to root) to be shipped."""
    out: list[Path] = []
    for p in sorted(root.rglob("*.py")):
        rel = p.relative_to(root)
        if any(part in _EXCLUDE_DIRS for part in rel.parts):
            continue
        if p.name in _EXCLUDE_FILES:
            continue
        out.append(rel)
    return out


def _ensure_init_pyc(zf: zipfile.ZipFile, rel_py_files: list[Path]) -> None:
    """Add an empty `__init__.pyc` for every package directory that lacks one,
    so the engine can `import script` / `import ui` as regular packages."""
    dirs: set[Path] = set()
    for rel in rel_py_files:
        d = rel.parent
        while d != Path(".") and d != Path(""):
            dirs.add(d)
            d = d.parent
    compiled = {p.parent / (p.name[:-3] + ".pyc") for p in rel_py_files}
    for d in sorted(dirs):
        init_rel = d / "__init__.pyc"
        if init_rel in compiled:
            continue
        if (d / "__init__.py") in rel_py_files:
            continue
        code = compile("", str(init_rel), "exec")
        pyc = _be._code_to_timestamp_pyc(code)
        zf.writestr(str(init_rel).replace("\\", "/"), pyc)


def compile_user_code(root: Path, out_pyd: Path,
                      remove_plaintext: bool = False) -> int:
    """Compile every author `.py` under root into a zipimport-able `game.pyd`.

    Returns the number of compiled modules. The container layout mirrors the
    source tree (script/main.pyc, ui/main_page.pyc, my_module.pyc, ...) so the
    engine can `import script` from it. When `remove_plaintext` is True the
    plaintext `script/` tree and `ui/main_page.py` are deleted afterwards
    (used by the demo distributor on a *copy*; keep False to preserve source).
    """
    py_files = _collect_author_py(root)
    if not py_files:
        print("[package] note: no author .py found, skipping game.pyd")
        return 0
    count = 0
    with zipfile.ZipFile(out_pyd, "w", zipfile.ZIP_DEFLATED) as zf:
        for rel in py_files:
            src = (root / rel).read_bytes()
            try:
                code = compile(src, str(rel).replace("\\", "/"), "exec")
            except SyntaxError as exc:
                print(f"[package] ERROR: syntax error in {rel}: {exc}")
                raise
            pyc = _be._code_to_timestamp_pyc(code)
            out_rel = str(rel.parent / (rel.stem + ".pyc")).replace("\\", "/")
            zf.writestr(out_rel, pyc)
            count += 1
        _ensure_init_pyc(zf, py_files)
    print(f"[package] compiled {count} author module(s) -> {out_pyd.name}")

    if remove_plaintext:
        script_dir = root / "script"
        if script_dir.is_dir():
            shutil.rmtree(script_dir)
        mp_py = root / "ui" / "main_page.py"
        if mp_py.is_file():
            mp_py.unlink()
    return count


# ---------------------------------------------------------------------------
# Author code (.py) -> game/ (directory of REAL Cython-compiled .pyd modules)
# ---------------------------------------------------------------------------
# Mirrors the MSVC environment the canonical build driver (sg_build_driver.py)
# sets up, so `setup.py build_ext` can find the compiler/SDK/Python headers
# without the user manually opening a "x64 Native Tools" shell. Cython mode is
# OPTIONAL (enabled via `package --method cython`); the zipimport `game.pyd`
# remains the zero-dependency default.
_MSVC = {
    "VS": r"D:\VS_C++",
    "V": "14.51.36231",
    "SDK": r"D:\Windows Kits\10",
    "SDKVER": "10.0.26100.0",
    "PY": r"C:\Users\DELL\AppData\Local\Programs\Python\Python310",
}


def _msvc_env() -> dict | None:
    """Return an env dict with MSVC + Win SDK + Python on PATH, or None if the
    toolchain is absent (Cython mode then cannot compile)."""
    MSVC = os.path.join(_MSVC["VS"], "VC", "Tools", "MSVC", _MSVC["V"])
    BIN = os.path.join(MSVC, "bin", "Hostx64", "x64")
    SDKINC = os.path.join(_MSVC["SDK"], "Include", _MSVC["SDKVER"])
    SDKLIB = os.path.join(_MSVC["SDK"], "Lib", _MSVC["SDKVER"])
    SDKBIN = os.path.join(_MSVC["SDK"], "bin", _MSVC["SDKVER"], "x64")
    PY = _MSVC["PY"]
    if not os.path.isdir(MSVC) or not os.path.isdir(PY):
        print(f"[package] note: MSVC/Python toolchain not found "
              f"({MSVC}); Cython mode unavailable")
        return None
    env = os.environ.copy()
    env["PATH"] = BIN + ";" + SDKBIN + ";" + PY + ";" + env.get("PATH", "")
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
    return env


def _strip_abi_tag(name: str) -> str:
    """'main.cp310-win_amd64.pyd' -> 'main.pyd' (drop the interpreter tag so the
    engine can `import script.main` from a plain `game/script/main.pyd`)."""
    if name.endswith(".pyd"):
        stem = name[:-4]
        stem = re.sub(r"\.cp3\d+.*$", "", stem)
        return stem + ".pyd"
    return name


def _cython_header(rel: Path) -> str:
    """Cython's pure-python mode requires every referenced name to be declared.
    Authors use the engine-injected `sg` (all scripts) and `sg_main` (main
    page) modules WITHOUT importing them, so Cython errors with
    "undeclared name not builtin: sg". Prepend the imports to the *stage copy*
    that actually gets compiled (the author's real source is never touched).

    `sg` is registered in sys.modules at engine init, so `import sg` is valid
    for every module. `sg_main` is created only when the main page loads, so it
    is prepended solely to the main_page module (importing it from the story
    script would fail, since the story loads first).
    """
    hdr = "import sg\n"
    if rel.parent.name == "ui" and rel.stem == "main_page":
        hdr += "import sg_main\n"
    return hdr


def _on_ro(func, p, exc_info):
    try:
        if not os.access(p, os.W_OK):
            os.chmod(p, stat.S_IWUSR)
            func(p)
    except OSError:
        pass


def compile_user_code_cython(root: Path, out_dir: Path) -> int:
    """Compile every author `.py` into a REAL native extension module (.pyd)
    via Cython, laid out as a `game/` package directory that mirrors the source
    tree (`game/script/main.pyd`, `game/ui/main_page.pyd`, ...). The runtime then
    just puts `game/` on sys.path and `import script.main` / `import ui.main_page`.

    Returns the number of compiled author modules. Requires Cython + the MSVC
    toolchain (see `_msvc_env`); if unavailable it prints a note and returns 0.
    """
    py_files = _collect_author_py(root)
    if not py_files:
        print("[package] note: no author .py found, skipping game/")
        return 0
    stage = Path(tempfile.mkdtemp(prefix="sg_cython_"))
    try:
        # 1) Mirror the package layout into a temp stage; synthesize __init__.py
        #    for any package dir so Cython treats them as real packages. Prepend
        #    the engine-injected module imports (see _cython_header) so Cython
        #    can resolve `sg` / `sg_main` statically.
        for rel in py_files:
            dest = stage / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            raw = (root / rel).read_bytes()
            text = raw.decode("utf-8-sig")
            dest.write_text(_cython_header(rel) + text, encoding="utf-8")
        pkgs: set[Path] = set()
        for rel in py_files:
            d = rel.parent
            while d != Path(".") and d != Path(""):
                pkgs.add(d)
                d = d.parent
        for d in sorted(pkgs):
            init_py = stage / d / "__init__.py"
            if not init_py.exists():
                init_py.write_text("")

        # 2) Build a setup.py that cythonizes + compiles inplace.
        setup_py = stage / "setup.py"
        mod_names = [str(rel.with_suffix("")).replace("\\", ".").replace("/", ".")
                     for rel in py_files]
        src_paths = [rel.as_posix() for rel in py_files]
        setup_py.write_text(
            "from setuptools import setup, Extension\n"
            "from Cython.Build import cythonize\n"
            f"MODS = {mod_names!r}\n"
            f"SRCS = {src_paths!r}\n"
            "exts = [Extension(m, [s]) for m, s in zip(MODS, SRCS)]\n"
            "setup(script_args=['build_ext', '--inplace'],\n"
            "      ext_modules=cythonize(exts, language_level=3))\n"
        )
        env = _msvc_env()
        if env is None:
            return 0
        proc = subprocess.run(
            [sys.executable, str(setup_py), "build_ext", "--inplace"],
            cwd=stage, env=env, capture_output=True, text=True,
        )
        if proc.returncode != 0:
            print(f"[package] ERROR: Cython build failed (rc={proc.returncode})")
            for line in (proc.stdout or "").splitlines()[-25:]:
                print("  ", line)
            for line in (proc.stderr or "").splitlines()[-25:]:
                print("  ", line)
            return 0

        # 3) Collect the inplace-compiled .pyd files. `build_ext --inplace`
        #    writes `<stem>.cp3xx-win_amd64.pyd` NEXT TO each source; we match
        #    per author module rather than rglob-ing ALL `*.pyd`, so we don't
        #    accidentally pull in setuptools' temp `build/` tree (which also
        #    contains .pyd copies and would pollute game/build/).
        out_dir.mkdir(parents=True, exist_ok=True)
        n_pyd = 0
        for rel in py_files:
            src_dir = stage / rel.parent
            matches = sorted(src_dir.glob(f"{rel.stem}.*.pyd"))
            if not matches:
                print(f"[package] warning: no compiled .pyd for {rel}; skipping")
                continue
            pyd = matches[0]
            new_rel = rel.parent / (rel.stem + ".pyd")   # drop the ABI tag
            dest = out_dir / new_rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(pyd, dest)
            n_pyd += 1
        # 3b) Emit an empty __init__.py for each package dir so game/ is a
        #     regular package tree (predictable relative imports in author
        #     code); otherwise it would only work via PEP 420 namespace pkgs.
        for d in sorted(pkgs):
            init_dest = out_dir / d / "__init__.py"
            if not init_dest.exists():
                init_dest.parent.mkdir(parents=True, exist_ok=True)
                init_dest.write_text("")
        print(f"[package] compiled {len(py_files)} author module(s) -> "
              f"{out_dir.name}/ ({n_pyd} .pyd files)")
        return len(py_files)
    finally:
        shutil.rmtree(stage, onerror=_on_ro)


# ---------------------------------------------------------------------------
# Art assets -> assets.rpa (SunsetGal "SGRP" format, engine-native readable)
# ---------------------------------------------------------------------------
def _vpk_key(pos: int) -> int:
    # Mirror of engine/src/resource/vpk.cpp::vpk_key (same obfuscation).
    return (0x5A + pos * 31 + 7) & 0xFF


def _crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def pack_rpa(assets_dir: Path, out_rpa: Path) -> int:
    """Pack assets_dir/** into a single `.rpa` (SGRP) archive.

    Virtual path of each file is ``assets/<rel>`` so the engine's existing
    `ResourceArchive::read("assets/...")` lookups keep working.
    """
    files: list[tuple[str, bytes]] = []
    for p in sorted(assets_dir.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(assets_dir).as_posix()
        files.append(("assets/" + rel, p.read_bytes()))
    if not files:
        print("[package] note: no assets found, skipping assets.rpa")
        return 0

    magic = b"SGRP"
    header_size = 4 + 4 + 4 + 4 + 8  # magic, version, flags, count, data_offset
    # Directory occupies [header_size, data_offset); data starts AT data_offset.
    # Entry layout (mirrors engine/src/resource/vpk.cpp::open):
    #   name_len u16 | name | offset u64 | size u64 | crc32 u32
    data_offset = header_size + sum(
        2 + len(name.encode("utf-8")) + 8 + 8 + 4 for name, _ in files)

    # Absolute data offsets: first file at data_offset, then cumulative sizes.
    offsets: list[int] = []
    cur = data_offset
    for _, data in files:
        offsets.append(cur)
        cur += len(data)

    entries = bytearray()
    for (name, data), off in zip(files, offsets):
        nb = name.encode("utf-8")
        entries += struct.pack("<H", len(nb)) + nb
        entries += struct.pack("<QQ", off, len(data))
        entries += struct.pack("<I", _crc32(data))

    out = bytearray(magic)
    out += struct.pack("<III", 1, 0, len(files))
    out += struct.pack("<Q", data_offset)
    out += entries  # the directory must be written before the data section
    for (name, data), off in zip(files, offsets):
        out += bytes(b ^ _vpk_key(off + i) for i, b in enumerate(data))

    out_rpa.write_bytes(bytes(out))
    print(f"[package] packed {len(files)} asset file(s) -> {out_rpa.name}")
    return len(files)


# ---------------------------------------------------------------------------
# Orchestration
# ---------------------------------------------------------------------------
def package(target: Path, *, remove_plaintext: bool = False,
            make_zip: bool = False, zip_path: Path | None = None,
            method: str = "zip") -> int:
    """Package a project in place: produce game.pyd (or game/) + assets.rpa.

    `method` selects the author-code packaging:
      * "zip"    (default, zero-dependency) — a single `game.pyd` zipimport
        container of compiled bytecode.
      * "cython" (optional, needs Cython + MSVC) — a `game/` directory of REAL
        native `.pyd` extension modules (stronger obfuscation; literal reading
        of the "打为动态链接库 .pyd" constraint).
    `remove_plaintext` deletes the plaintext `.py` / loose `assets/` afterwards
    (distribution use on a copy). `make_zip` additionally writes a clean
    distributable zip (excludes plaintext author code and loose assets).
    """
    target = Path(target)
    if method == "cython":
        n_code = compile_user_code_cython(target, target / "game")
    else:
        n_code = compile_user_code(target, target / "game.pyd",
                                   remove_plaintext=remove_plaintext)
    assets_dir = target / "assets"
    if assets_dir.is_dir():
        rpa_path = target / "assets.rpa"
        n_assets = pack_rpa(assets_dir, rpa_path)
        if remove_plaintext and n_assets > 0:
            shutil.rmtree(assets_dir)

    if remove_plaintext and method == "cython":
        # Cython mode keeps source by default; --clean also strips plaintext.
        script_dir = target / "script"
        if script_dir.is_dir():
            shutil.rmtree(script_dir)
        mp_py = target / "ui" / "main_page.py"
        if mp_py.is_file():
            mp_py.unlink()

    if make_zip:
        zp = zip_path or (target.parent /
                          f"{target.name}.zip")
        _zip_clean(target, zp)
        size_mb = zp.stat().st_size / (1024 * 1024)
        print(f"[package] distributable: {zp.name} ({size_mb:.1f} MB)")

    if not remove_plaintext:
        artefact = "game/" if method == "cython" else "game.pyd"
        print(f"[package] source .py / assets/ kept ({artefact} + assets.rpa "
              f"take precedence at runtime). Re-run package after edits, or "
              f"launch with --loose to use plaintext.")
    return n_code


# Excluded from a clean distributable zip: plaintext author code + loose assets
# + engine/dev scratch. game.pyd + assets.rpa + json + fonts + README ship.
_ZIP_EXCLUDE_DIRS = _EXCLUDE_DIRS | {"assets"}
_ZIP_EXCLUDE_FILES = _EXCLUDE_FILES
_ZIP_EXCLUDE_SUFFIXES = {".pyi", ".log"}


def _zip_clean(root: Path, zip_path: Path) -> int:
    count = 0
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as zf:
        for path in sorted(root.rglob("*")):
            if not path.is_file():
                continue
            rel = path.relative_to(root)
            if any(part in _ZIP_EXCLUDE_DIRS for part in rel.parts):
                continue
            if path.name in _ZIP_EXCLUDE_FILES:
                continue
            if rel.suffix in _ZIP_EXCLUDE_SUFFIXES:
                continue
            # Drop plaintext author .py (packed into game.pyd instead).
            if rel.suffix == ".py":
                continue
            arcname = f"{root.name}/{rel.as_posix()}"
            zf.write(path, arcname)
            count += 1
    return count


def main() -> int:
    argv = sys.argv[1:]
    if not argv:
        print("Usage: python package_project.py <project_dir> "
              "[--zip name] [--clean] [--method zip|cython]")
        return 1
    project = Path(argv[0])
    if not project.is_dir():
        print(f"[package] not a project directory: {project}")
        return 1
    make_zip = False
    zip_name = None
    clean = False
    method = "zip"
    i = 1
    while i < len(argv):
        a = argv[i]
        if a == "--zip" and i + 1 < len(argv):
            make_zip = True
            zip_name = argv[i + 1]
            i += 2
        elif a == "--clean":
            clean = True
            i += 1
        elif a == "--method" and i + 1 < len(argv):
            method = argv[i + 1]
            i += 2
        else:
            i += 1
    if method not in ("zip", "cython"):
        print(f"[package] unknown --method '{method}' (use zip|cython)")
        return 1
    zp = Path(zip_name) if zip_name else None
    package(project, remove_plaintext=clean,
            make_zip=make_zip, zip_path=zp, method=method)
    return 0


if __name__ == "__main__":
    sys.exit(main())
