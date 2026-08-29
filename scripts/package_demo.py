#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Package the SunsetGal demo project into a clean, self-contained distributable.

Tech-stack contract (see docs/TECH_STACK.md):
  * The engine ships a *lightweight* embedded Python (python310.dll + Lib/) so
    end users need no Python install. That interpreter bundle is the only
    "Python" that executes at runtime.
  * Author code is multi-file `.py`. It is NOT shipped as plaintext. The shared
    `package_project.py` compiles every author `.py` to bytecode and stores it
    inside a single `.pyd` container (`game.pyd`, a zipimport-able archive). The
    engine imports the `script` module from that container at boot.
  * Art assets are packed into a single `.rpa` archive (SunsetGal "SGRP"
    format: XOR-obfuscated, engine-native readable; compatible drop-in for the
    older `.vpk`). Loose `assets/` is never shipped.
  * Creating a project (`sunset-gal make`) and packaging (`sunset-gal package`
    / this script) never *execute* the project's Python — only compile + zip.

This script = demo distributor. It stages an allowlisted copy of the demo,
calls the shared packager with `--clean` (so plaintext is removed on the
*copy*, never the source), then zips the stage for the NSIS installer.
The generic `sunset-gal package <project>` path uses `package_project.py`
directly without `--clean`, keeping the author's source intact.

The produced zip is fully self-contained: extract anywhere and double-click
`run.exe`. No install, no external Python, no network.

Run from the repo root:
    python scripts/package_demo.py
"""
from __future__ import annotations

import json
import shutil
import sys
import zipfile
from pathlib import Path

# Shared, reusable packager (compile .py -> game.pyd / game/, pack assets -> .rpa).
from package_project import compile_user_code, compile_user_code_cython, pack_rpa


REPO = Path(__file__).resolve().parent.parent
# The runtime demo is deployed by the build driver to ``..\SunsetGal-code_example``
# (repo parent), NOT inside the repo.
DEMO = REPO.parent / "SunsetGal-code_example"
DIST = REPO / "dist"

# Player payload: only these top-level entries ship. Everything else in the demo
# folder (CLI companion, dev stubs, preview screenshots, logs, diagnostic
# markdown, plaintext author code, loose assets) is excluded or pre-compiled.
ALLOWLIST = {
    "run.exe",                 # the player runtime (double-click entry)
    "python310.dll",           # self-contained Python runtime
    "python",                  # curated Python Lib bundle
    "script",                  # plaintext authored code; compiled into game.pyd/game/ then removed
    "game.pyd",                # author code, compiled bytecode container (replaces script/) [--method zip]
    "game",                    # author code, real .pyd modules (replaces script/) [--method cython]
    "assets.rpa",              # art assets archive (preferred; replaces loose assets/)
    "assets.vpk",              # legacy art archive (kept for backward-compat if no loose assets)
    "ui",                      # JSON config only (dialogue.json / main_page.json);
                                #   ui/main_page.py is compiled into game.pyd
    "sg_project.json",         # project manifest (name/entry/font)
    "ChironGoRoundTC-700B.ttf",  # font referenced by the project
    "NaiLaoTi.ttf",            # font referenced by the project
    "README.md",               # player-facing readme
}


def _on_ro(func, path, exc_info):
    # shutil.rmtree fails on read-only files (e.g. a freshly copied
    # python310.dll). Clear the read-only bit and retry, like the build driver.
    try:
        import os
        os.chmod(path, 0o777)
        func(path)
    except OSError:
        raise


def load_meta() -> tuple[str, str]:
    meta_path = DEMO / "sg_project.json"
    if meta_path.is_file():
        try:
            meta = json.loads(meta_path.read_text(encoding="utf-8-sig"))
            return meta.get("name", "demo"), meta.get("version", "0.0.0")
        except Exception as exc:  # noqa: BLE001
            print(f"[package] warning: could not read sg_project.json: {exc}")
    return "demo", "0.0.0"


def stage(src: Path, dst: Path) -> list[str]:
    """Copy only the allowlisted top-level entries (files or dirs)."""
    copied: list[str] = []
    if not src.is_dir():
        return copied
    dst.mkdir(parents=True, exist_ok=True)
    for name in sorted(ALLOWLIST):
        entry = src / name
        if not entry.exists():
            print(f"[package] note: allowlisted entry missing, skipped: {name}")
            continue
        target = dst / name
        if entry.is_dir():
            shutil.copytree(entry, target)
            copied.append(name + "/")
        else:
            shutil.copy2(entry, target)
            copied.append(name)
    return copied


def zip_tree(root: Path, zip_path: Path) -> int:
    count = 0
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as zf:
        for path in sorted(root.rglob("*")):
            if path.is_file():
                arcname = f"{root.name}/{path.relative_to(root).as_posix()}"
                zf.write(path, arcname)
                count += 1
    return count


def main() -> int:
    if not DEMO.is_dir():
        print(f"[package] demo folder not found: {DEMO}")
        return 1

    name, version = load_meta()
    out_name = f"SunsetGal-{name}-{version}.zip"
    DIST.mkdir(parents=True, exist_ok=True)
    zip_path = DIST / out_name

    # --method selects the author-code packaging: "zip" (default, game.pyd
    # bytecode container) or "cython" (game/ of real .pyd extension modules).
    method = "zip"
    args = sys.argv[1:]
    if "--method" in args:
        idx = args.index("--method")
        if idx + 1 < len(args):
            method = args[idx + 1]

    # Keep a clean, whitelist-only staging dir as the source for the NSIS
    # installer (packaging/SunsetGal-installer.nsi reads ..\dist\stage).
    stage_dir = DIST / "stage"
    if stage_dir.exists():
        shutil.rmtree(stage_dir, onerror=_on_ro)

    print(f"[package] staging {DEMO} -> {stage_dir} (method={method})")
    copied = stage(DEMO, stage_dir)
    print(f"[package] copied {len(copied)} entries: {', '.join(copied)}")

    # 1) Author code -> game.pyd (zip) or game/ (cython). remove_plaintext is
    #    True here because we operate on a *copy* (the stage), never the source.
    if method == "cython":
        n_code = compile_user_code_cython(stage_dir, stage_dir / "game")
        # cython mode also strips plaintext author code on the copy.
        sd = stage_dir / "script"
        if sd.is_dir():
            shutil.rmtree(sd)
        mp_py = stage_dir / "ui" / "main_page.py"
        if mp_py.is_file():
            mp_py.unlink()
    else:
        game_pyd = stage_dir / "game.pyd"
        n_code = compile_user_code(stage_dir, game_pyd, remove_plaintext=True)

    # 2) Art assets -> assets.rpa, then drop the loose assets tree.
    assets_dir = stage_dir / "assets"
    if assets_dir.is_dir():
        rpa_path = stage_dir / "assets.rpa"
        n_assets = pack_rpa(assets_dir, rpa_path)
        if n_assets > 0:
            shutil.rmtree(assets_dir)

    print(f"[package] zipping -> {zip_path}")
    n = zip_tree(stage_dir, zip_path)

    size_mb = zip_path.stat().st_size / (1024 * 1024)
    print(f"[package] done: {zip_path.name} ({n} files, {size_mb:.1f} MB)")
    print("[package] self-contained: extract anywhere and run run.exe")
    print(f"[package] clean stage kept at {stage_dir} for the NSIS installer")
    return 0


if __name__ == "__main__":
    sys.exit(main())
