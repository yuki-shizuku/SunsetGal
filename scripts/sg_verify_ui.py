#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
sg_verify_ui.py -- headless UI regression for the SunsetGal runtime.

Drives the SHIPPED demo deployment (<demo>/run.exe) with the runtime's
deterministic headless hooks and asserts real artifacts, with NO GUI key
injection (SendMessage/Popen injection proved unreliable: spdlog pipe
buffering, ~32fps --shot cadence, communicate() timeouts).

Hooks exercised (all self-exiting, so subprocess.run() is safe):
    --auto-quick-save    F5-equivalent on the first Story frame -> writes
                         save/slot_1.png via the G3.1 thumbnail pipeline
                         (box-filtered 480x270 PNG next to slot_1.json).
    --start-mode save    force-open the save-slot picker (thumbnail grid).
    --start-mode load    force-open the load-slot picker.
    --start-mode settings force-open the Settings overlay (fullscreen row).
    --pause              force-open the pause overlay.
    --shot out.png --frames N    render N frames, capture, self-exit(0).

Scenarios:
    a_story      thumbnail pipeline + story dialogue-text visibility
    b_save_grid  save-slot grid renders over an archive-mounted background
    c_load_grid  load-slot grid renders
    d_pause      pause overlay renders (regression guard for the P0
                 last-input-device / hover-vs-keyboard fix)

The demo's save/ dir is snapshotted before the run and restored afterwards,
so the script is side-effect-free. Requires a deployment: run
`python scripts/sg_build_driver.py run` first.

Usage:
    python scripts/sg_verify_ui.py
    SG_DEMO_DIR=<path> SG_VERIFY_OUT=<path> python scripts/sg_verify_ui.py

Exit code 0 = all HARD assertions pass (soft warnings are reported, not
fatal). Screenshots + per-scenario logs land in <SG_VERIFY_OUT>/ (default
D:\\SGbuild\\verify_ui_out).
"""

import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEMO = os.path.abspath(os.environ.get(
    "SG_DEMO_DIR", os.path.join(ROOT, "..", "SunsetGal-code_example")))
OUT = os.path.abspath(os.environ.get("SG_VERIFY_OUT", r"D:\SGbuild\verify_ui_out"))

RUN = os.path.join(DEMO, "run.exe")
MANIFEST = os.path.join(DEMO, "sg_project.json")
SAVE_DIR = os.path.join(DEMO, "save")
TIMEOUT = 180            # seconds per scenario (generous; --shot self-exits)
MIN_GRID_BYTES = 8192    # a real grid frame (white slots + thumbnails + text)
                         # compresses far above this; a blank frame won't.

CUR = "?"                # current scenario name, for failure labels
hard_failures = []
soft_warnings = []


def log(msg):
    print(msg, flush=True)


def png_size(path):
    """Return (w, h) of a PNG by parsing its IHDR, or None if not a valid PNG."""
    try:
        with open(path, "rb") as f:
            head = f.read(24)
        if head[:8] != b"\x89PNG\r\n\x1a\n":
            return None
        w, h = struct.unpack(">II", head[16:24])
        return w, h
    except OSError:
        return None


def check(label, passed):
    """HARD assertion: records a failure that fails the whole run."""
    log("  [%s] %s" % ("ok" if passed else "FAIL", label))
    if not passed:
        hard_failures.append("%s :: %s" % (CUR, label))
    return passed


def soft_check(label, passed):
    """SOFT assertion: reported, does not fail the run."""
    log("  [%s] %s (soft)" % ("ok" if passed else "warn", label))
    if not passed:
        soft_warnings.append("%s :: %s" % (CUR, label))
    return passed


def engine_shot_size(text):
    """Parse the renderer's own report of the screenshot size from the log:
    'screenshot saved: <path> (WxH, frame N)'. The renderer tracks the real
    device-pixel size (per-monitor DPI V2 scales the config size up on HiDPI
    displays), so the PNG is compared against THIS, not the config size."""
    m = re.search(r"screenshot saved:.*?\((\d+)x(\d+), frame", text)
    if not m:
        return None
    return int(m.group(1)), int(m.group(2))


def shot_checks(text, shot, W, H):
    """Common screenshot assertions for every scenario."""
    eng = engine_shot_size(text)
    check("engine reported screenshot size", eng is not None)
    if eng is not None:
        check("PNG matches engine-reported %dx%d" % eng,
              png_size(shot) == eng)
        ratio = (float(W) / H)
        ar_err = abs((float(eng[0]) / eng[1]) - ratio) / ratio
        check("aspect ratio within 3%% of configured %d:%d" % (W, H),
              ar_err < 0.03)
    check("frame has real content (>%d bytes)" % MIN_GRID_BYTES,
          os.path.isfile(shot) and os.path.getsize(shot) > MIN_GRID_BYTES)


def snapshot_save():
    """Copy every file in <demo>/save aside so the run can be reverted."""
    if not os.path.isdir(SAVE_DIR):
        return None
    tmp = tempfile.mkdtemp(prefix="sg_save_snap_")
    for name in os.listdir(SAVE_DIR):
        src = os.path.join(SAVE_DIR, name)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(tmp, name))
    return tmp


def restore_save(tmp):
    """Restore the pre-run save/ state: drop files the run created, put the
    originals back (slot_1.json/png, read_flags.json, settings.json)."""
    if tmp is None:
        return
    os.makedirs(SAVE_DIR, exist_ok=True)
    for name in os.listdir(SAVE_DIR):
        if not os.path.exists(os.path.join(tmp, name)):
            try:
                os.remove(os.path.join(SAVE_DIR, name))
            except OSError:
                pass
    for name in os.listdir(tmp):
        shutil.copy2(os.path.join(tmp, name), os.path.join(SAVE_DIR, name))


def _run_once(cmd, shot):
    """Run run.exe once; returns (returncode, log_text) or (None, None) on
    timeout. run.exe self-exits after --shot, so waiting is safe."""
    try:
        r = subprocess.run(cmd, cwd=DEMO, timeout=TIMEOUT,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        return r.returncode, r.stdout.decode("utf-8", errors="replace")
    except subprocess.TimeoutExpired:
        log("  [FAIL] timed out after %ds (shot: %s)" % (TIMEOUT, shot))
        return None, None


def run_scenario(name, args):
    """Run run.exe with extra args, capture output, persist log + shot.

    A failed run is retried ONCE: the demo has shown a rare transient failure
    mode (bundle-discovery hiccup -> exit 2). A retry that passes is reported
    as a soft warning (transient, not a regression); a second failure is a
    hard failure."""
    global CUR
    CUR = name
    shot = os.path.join(OUT, name + ".png")
    logp = os.path.join(OUT, name + ".log")
    os.makedirs(OUT, exist_ok=True)
    log("\n=== scenario %s: run.exe %s" % (name, " ".join(args)))
    cmd = [RUN] + args + ["--shot", shot]
    rc, text = _run_once(cmd, shot)
    if rc is None or rc != 0:
        reason = "timed out" if rc is None else "exit code %d" % rc
        log("  %s -- retrying once..." % reason)
        rc, text = _run_once(cmd, shot)
        if rc == 0:
            log("  recovered on retry (transient failure, not a regression)")
            soft_warnings.append("%s :: transient failure recovered on retry" % name)
        elif rc is None:
            hard_failures.append("%s :: timeout" % name)
            return None, shot
    if text is not None:
        with open(logp, "w", encoding="utf-8") as f:
            f.write(text)
    ok = rc == 0
    log("  exit code %d (%s)" % (rc, "ok" if ok else "FAIL"))
    check("process exits 0 (headless self-exit)", ok)
    return text, shot


def grid_checks(name, text, shot, W, H):
    shot_checks(text, shot, W, H)
    check("no broken-archive background errors",
          "background not found" not in text)


def main():
    for _s in (sys.stdout, sys.stderr):
        try:
            _s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    if not os.path.isfile(RUN):
        log("ERROR: %s not found.\n"
            "Deploy first: python scripts/sg_build_driver.py run" % RUN)
        return 1
    if not os.path.isfile(MANIFEST):
        log("ERROR: %s not found. SG_DEMO_DIR points at a non-demo dir?" % MANIFEST)
        return 1

    with open(MANIFEST, encoding="utf-8-sig") as f:
        cfg = json.load(f)
    W, H = cfg["window"]["width"], cfg["window"]["height"]

    log("SunsetGal UI regression")
    log("  demo : %s" % DEMO)
    log("  out  : %s" % OUT)
    log("  size : %dx%d" % (W, H))

    snap = snapshot_save()

    # ---- a: thumbnail pipeline + story dialogue ---------------------------
    text, shot = run_scenario(
        "a_story", ["--auto-quick-save", "--frames", "150"])
    if text is not None:
        thumb = os.path.join(SAVE_DIR, "slot_1.png")
        check("save/slot_1.png thumbnail written", os.path.isfile(thumb))
        check("thumbnail is 480x270", png_size(thumb) == (480, 270))
        check("log: 'wrote thumbnail for slot 1'",
              "wrote thumbnail for slot 1" in text)
        shot_checks(text, shot, W, H)
        soft_check("dialogue text VISIBLE ([Verify] band)",
                   "[Verify]" in text and "VISIBLE" in text)
        check("no broken-archive background errors",
              "background not found" not in text)

    # ---- b: save-slot grid ------------------------------------------------
    text, shot = run_scenario("b_save_grid", ["--start-mode", "save",
                                              "--frames", "90"])
    if text is not None:
        grid_checks("b_save_grid", text, shot, W, H)

    # ---- c: load-slot grid ------------------------------------------------
    text, shot = run_scenario("c_load_grid", ["--start-mode", "load",
                                              "--frames", "90"])
    if text is not None:
        grid_checks("c_load_grid", text, shot, W, H)

    # ---- d: pause overlay (P0 regression guard) ---------------------------
    text, shot = run_scenario("d_pause", ["--pause", "--frames", "90"])
    if text is not None:
        grid_checks("d_pause", text, shot, W, H)

    # ---- f: Settings overlay (fullscreen-variable regression guard) --------
    # Force-open the Settings overlay via --start-mode settings. When the
    # author leaves keys.fullscreen bound (default in the demo template) the
    # 6th (fullscreen) row is present; the frame must render real content with
    # no broken-archive errors.
    text, shot = run_scenario("f_settings", ["--start-mode", "settings",
                                             "--frames", "90"])
    if text is not None:
        grid_checks("f_settings", text, shot, W, H)

    # ---- e: true crossfade (P2) -- the old background must fade OUT while
    # the new one fades IN (no black flash). The --crossfade hook plays
    # BG.jpg -> title.png at story start. We capture a pre-blend frame
    # (--frames 1, t~0, essentially pure BG.jpg) and a mid-blend frame
    # (--frames 45, t~0.3-0.6) and assert the blended frame DIFFERS from
    # the pre-blend frame -- proving the crossfade overlay actually
    # rendered both backgrounds, not just a static image or a black wipe.
    txt_pre, shot_pre = run_scenario("e_crossfade_pre", ["--crossfade", "--frames", "1"])
    txt_mid, shot_mid = run_scenario("e_crossfade_mid", ["--crossfade", "--frames", "75"])
    if txt_mid is not None:
        shot_checks(txt_mid, shot_mid, W, H)
        check("crossfade frame has real content (>%d bytes)" % MIN_GRID_BYTES,
              os.path.isfile(shot_mid) and os.path.getsize(shot_mid) > MIN_GRID_BYTES)
    if txt_pre is not None and txt_mid is not None:
        sp = os.path.getsize(shot_pre) if os.path.isfile(shot_pre) else 0
        sm = os.path.getsize(shot_mid) if os.path.isfile(shot_mid) else 0
        check("crossfade blend rendered (mid frame differs from pre-blend, %d vs %d bytes)" % (sm, sp),
              sp > MIN_GRID_BYTES and sm > MIN_GRID_BYTES and abs(sm - sp) > 1024)

    restore_save(snap)

    log("\n=== summary ===")
    if hard_failures:
        log("HARD FAILURES (%d):" % len(hard_failures))
        for f in hard_failures:
            log("  - " + f)
        log("artifacts: %s" % OUT)
        return 1
    log("all hard assertions passed")
    if soft_warnings:
        log("soft warnings (%d):" % len(soft_warnings))
        for w in soft_warnings:
            log("  - " + w)
    log("artifacts: %s" % OUT)
    log("VERIFY_UI_DONE_OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
