# SunsetGal — Developer Handover Document

**Date:** 2026-08-28
**Milestone:** Phases 1–5 complete; main-page UI + save/load + settings storage wired end-to-end.
**Audience:** next developer picking up the codebase
**Status:** Windows-native 2D VN engine — all core phases (DX12 + DirectWrite, embedded Python scripting, XAudio2 audio, SGVK .vpk packaging, tests + crash dumps) are implemented and verified via the standalone sample `SunsetGal-code_example/` (sibling at `../SunsetGal-code_example`). The sample now boots to a configurable 5-button title screen, supports Settings/Continue/Load/Save/Quit actions, ships a self-contained `python/` bundle, and passes the Catch2 suite (**163 assertions / 17 cases**). Next: interactive QA of the settings/load overlays, runtime polish, then deferred features (SDF fonts, OGG/MP3/FLAC streaming, DPI adaptive UI).

---

## 1. TL;DR — What was just verified working

| Check | Result |
| --- | --- |
| `python scripts/sg_build_driver.py run clean` | Configures + builds into the ASCII dir `D:\SGbuild`, then deploys `run.exe` + `python310.dll` + `sunset-gal.exe` to `bin/`. First time FetchContent pulls fmt + spdlog (~minutes); incremental builds are seconds. |
| `cmake --build` (incremental) | Reuses the previously-configured toolchain (MSVC + Ninja) in seconds. |
| `bin\run.exe` (≈520 KB) | Launches a real Win32 window (1280×720 default) with a 60 Hz script tick loop and the 5-button main page. |
| `bin\sunset-gal.exe version` | Prints `sunset-gal CLI 0.1.0  (engine 0.2.0)`. |
| `bin\sunset-gal.exe help` | Prints command usage. |
| `bin\sunset-gal.exe package ..\SunsetGal-code_example` | Compiles author `.py` → `game.pyd` (or `game/` with `--method cython`) and packs `assets/` → `assets.rpa` (SGRP). Legacy `build` now forwards here with a deprecation warning. |
| `bin\sunset-gal.exe info ..\SunsetGal-code_example` | Prints the project manifest fields, resource-archive detection (rpa / vpk / loose), script container (`game.pyd` / `game/` / plaintext) and save-slot counts. |
| `bin\sunset-gal.exe list ..\SunsetGal-code_example` | Recursively lists `assets/` + `script/` + `ui/` source files with sizes. |
| `bin\sunset-gal.exe clean ..\SunsetGal-code_example` | Deletes ONLY generated artifacts (`game.pyd` / `game/` / `assets.rpa` / `assets.vpk`) — never author sources. |
| `bin\run.exe ..\SunsetGal-code_example` | Runs the demo: DX12 scene + Python script driving dialogue/menu + BGM from `assets.vpk` (falls back to loose files). |
| `bin\run.exe ..\SunsetGal-code_example --shot preview.png --frames 1 --loose` | Headless render of the **5-button main page**; exits after the PNG is written. |
| `save/settings.json` + `save/slot_*.json` | Runtime persists settings (master volume, text speed, font scale) and save slots; replay-based load resumes a generator coroutine from the top using recorded choices. |
| `D:\SGbuild\bin\sg_tests.exe` | Catch2 headless suite (built via `python scripts/sg_build_driver.py tests`); includes script replay + save/load + demo integration tests. |
| `python scripts/sg_build_driver.py verify-ui` | Headless UI regression on the **deployed demo** (`scripts/sg_verify_ui.py`): asserts the thumbnail pipeline (`--auto-quick-save` → `save/slot_1.png` 480×270 + log), the save/load slot grids (`--start-mode save\|load`), the pause overlay (`--pause`), and a true **crossfade** render (`--crossfade` → `e_crossfade` asserts the blended mid-frame differs from the pre-blend frame), plus archive health. Snapshots & restores demo `save/`; shots+logs → `D:\SGbuild\verify_ui_out`; failed scenarios retried once (transient bundle-discovery hiccups = soft warning). Exit 0 = all hard assertions pass. |
| `bin\sunset-gal.exe make my_novel` | Scaffolds `my_novel/` from `templates/default_project/`. |
| `D:\SGbuild\lib\sg_engine.lib` (~1.5 MB) | Static engine library; links both executables. |
| `D:\SGbuild\lib\fmt.lib` | `fmt` 10.2.1 (FetchContent). |
| `D:\SGbuild\lib\spdlog.lib` | `spdlog` 1.13.0 (FetchContent, `SPDLOG_FMT_EXTERNAL=ON`). |

The build **compiles with zero errors on MSVC 19.51** (Visual Studio 17 2022 / MSVC toolset 14.51). A few harmless warnings appear: `C4100` (unreferenced parameter) and `C4456` (shadowed local declaration) in the renderer, and occasionally `C4819` ("characters not representable in code page 936") for `.cpp`/`.h` that use an em-dash or middle-dot in a comment — all benign.

---

## 2. Repository map

```
SunsetGal/
├── CMakeLists.txt          # Top-level project (C++23, MSVC default flags)
├── vcpkg.json              # Opt-in vcpkg manifest (no builtin-baseline; FetchContent is the default path)
├── README.md               # Marketing + Quick Start overview (English + 中文)
├── docs/
│   ├── ARCHITECTURE.md     # Module design + thread model
│   └── HANDOVER.md         # ← this file
│
├── engine/                 # sg_engine — static library
│   ├── CMakeLists.txt      # fmt/spdlog resolution; sg_engine source list
│   ├── include/sunset/
│   │   ├── sunset.h        # Umbrella include + engine_version()
│   │   ├── core/
│   │   │   ├── application.h
│   │   │   └── window.h
│   │   ├── render/renderer.h
│   │   ├── audio/audio_engine.h
│   │   ├── font/font_renderer.h
│   │   ├── script/script_host.h
│   │   └── resource/vpk.h
│   └── src/
│       ├── core/{application,window}.cpp   ← REAL Win32
│       ├── render/renderer.cpp             ← REAL DX12
│       ├── audio/audio_engine.cpp          ← REAL XAudio2
│       ├── font/font_renderer.cpp          ← REAL DirectWrite
│       ├── script/script_host.cpp          ← REAL embedded Python 3.10 + save/load replay
│       └── resource/vpk.cpp                ← REAL SGVK v1
│
├── cli/                    # sunset-gal.exe
│   ├── CMakeLists.txt
│   └── src/{main.cpp,commands.h,commands.cpp}  ← real `make`/`package`/`run`/`info`/`list`/`clean`/`version`
│
├── runtime/                # run.exe — links sg_engine + Run main()
│   ├── CMakeLists.txt
│   ├── src/main.cpp        # main loop, scene/state machine, settings/save/load UI
│   ├── src/crash_handler.cpp
│   ├── src/ui_geometry.h   # main-page + dialogue hit geometry; shared with unit tests
│   └── python/             # optional self-contained Python 3.10 bundle (created by scripts/bundle_python.py)
│
├── templates/default_project/        # Scaffolding source (`make <name>`)
│   ├── sg_project.json
│   ├── README.md
│   ├── sg.pyi              # type stub for editor autocomplete of the `sg` API
│   ├── script/main.py      # canonical authoring script (real Python)
│   └── ui/dialogue.json
│
├── scripts/
│   ├── build.cmd           # Pure-ASCII shim that prefers pwsh, falls back to powershell 5.1
│   ├── build.ps1           # Main build script: MSVC detect → vcvars → CMake → Ninja
│   ├── sg_build_driver.py  # UTF-16-safe build driver used for CI-style builds
│   ├── bundle_python.py    # Create runtime/python/ self-contained Python 3.10 bundle
│   ├── gen_demo_assets.py  # Synthesizes demo BGM WAV
│   ├── check_vpk.py        # vpk integrity smoke test
│   └── check_preview.py    # screenshot pixel sanity check
│
└── .workbuddy/memory/      # Workspace memory (build notes per session)
    ├── MEMORY.md
    └── YYYY-MM-DD.md
```

---

## 3. What's real vs. what's a stub

| Subsystem | Status | What's there | What's missing |
| --- | --- | --- | --- |
| `core::Application` | ✅ Real | pImpl orchestrator. `init()` opens Window + all subsystems; `run()` is the 60 Hz main loop. | Nothing critical. |
| `core::Window` | ✅ Real | Full Win32 implementation: `WNDCLASSEXW`, `AdjustWindowRect`, `CreateWindowExW`, `WM_CLOSE`/`WM_SIZE`/`WM_DESTROY` handled by a static `Registry` indexed by `HWND`. Mutex-protected. Per-monitor DPI awareness (V2). Keyboard event queue (`key_pressed`, edge-triggered). Mouse click queue (`on_click`, `pop_click`) + hover cursor. | Nothing critical. |
| `render::Renderer` | ✅ Real | Full DX12: device, FLIP_DISCARD swap chain, per-frame command ring + fence, GPU-visible RTV(3)+SRV(1024) heap, root signature, 2 PSOs (texture / R8 alpha), dynamic VB ring (3×8192 quads), WIC decode, async upload, 9-slice, rotation, tint, `capture_frame` readback, resize. | SDF text (atlas is currently direct grayscale alpha) — future perf. |
| `font::FontRenderer` | ✅ Real | DirectWrite system + TTF file loading; `CreateGlyphRunAnalysis` `NATURAL`+`ALIASED_1x1` grayscale raster; dynamic 1024×1024 atlases; lazy glyph cache. | SDF baking — future. |
| `audio::AudioEngine` | ✅ Real | XAudio2 `IXAudio2` + mastering + source voices; RIFF/WAVE decode (PCM 8/16, IEEE float, EXTENSIBLE); `load`/`load_mem`/`play(loop)`/`stop`/`set_volume`. | OGG/MP3/FLAC streaming (miniaudio) — future. |
| `script::ScriptHost` | ✅ Real | Embedded CPython 3.10 (hand-rolled C API): `sg` module (`log/background/show/say/menu/end`), generator-driven coroutines, menu cursor state. **Replay-based save/load**: `step_index()`, `choice_path()`, `record_choice()`, `replay_to(target, choices)`. | `label`/`jump` flow control, `choice` alias — future. |
| `resource::ResourceArchive` | ✅ Real | SGVK v1 `.vpk`: header + offset directory (name/offset/size/CRC32) + position-keyed XOR data; lazy `read()` with decryption; loose-fs fallback. | Streaming/random-access decode — future. |
| CLI `make` / `package` / `run` / `info` / `list` / `clean` | ✅ Real | `make` scaffolds from template; `package` compiles author `.py` → `game.pyd` (zip) or `game/` (cython) and packs art → `assets.rpa`; `run` launches `run.exe <dir>`; `info` / `list` / `clean` inspect and clean generated artifacts. `build` is deprecated (forwards to package). | `--target` / release signing — future. |
| `runtime` | ✅ Real | Main loop drives `Story`/`Settings`/`LoadSlots` modes. Configurable title screen (`ui/main_page.json`), F5 quick-save, slot JSON persistence, settings overlay. | Interactive QA + overlay polish — next. |

All core subsystems are now real; remaining work is polish and deferred features (SDF fonts, streaming codecs, `label`/`jump`).

---

## 4. How to build (verified)

### Prerequisites

| Requirement | Notes |
| --- | --- |
| **Windows 10 / 11** | Required — the project links `d3d12.lib` / `dwrite.lib` / `xaudio2.lib` |
| **Visual Studio 17 2022** (Build Tools or Community) | Must include the **"Desktop development with C++"** workload (gives MSVC + Windows SDK). |
| **CMake ≥ 3.25** | Bundled with Visual Studio Installer; or install independently. |
| **Ninja** *(optional but recommended)* | `winget install Ninja-build.Ninja`. Without it, the script uses Visual Studio generator (slower). |
| **Vcpkg** *(optional)* | Only needed if you want to bypass FetchContent. Set `VCPKG_ROOT` env var; the script respects it. |

> **Not supported:** MinGW / GCC. The DX12 / DirectWrite / XAudio2 libraries do not exist outside MSVC. The build script detects and explicitly errors out if it finds `g++` but no MSVC.

### Quick build (canonical, direct — no API needed)

The single build entry point is **`scripts/sg_build_driver.py`**. It sets the
MSVC / Windows SDK / Python env itself (no "Developer Command Prompt"), builds
into the pure-ASCII dir `D:\SGbuild` (a CJK build dir breaks CMake's
FetchContent step under the GBK console codepage), and deploys `run.exe` +
`python310.dll` + `sunset-gal.exe` to `<repo>\bin` and to
`..\SunsetGal-code_example`.

```powershell
# From the repo root, in any Windows terminal:
python scripts/sg_build_driver.py run            # build run.exe + deploy (fast, incremental)
python scripts/sg_build_driver.py run clean      # wipe D:\SGbuild and rebuild from scratch
python scripts/sg_build_driver.py sunset-gal     # build the sunset-gal CLI tool
python scripts/sg_build_driver.py tests          # build + run the Catch2 suite (fetches Catch2 on first configure)
```

> `run` / `sunset-gal` are **Release** builds (link the shipped `python310.lib`);
> Debug would require the absent `python310_d.lib`. `tests` enables
> `SG_BUILD_TESTS=ON` (Catch2 download is slow on first configure; later builds
> are incremental).

### Verify the build

```powershell
.\bin\sunset-gal.exe version
# sunset-gal CLI 0.1.0  (engine 0.2.0)

.\bin\sunset-gal.exe help
# SunsetGal CLI (sunset-gal) — 2D Visual Novel engine toolchain
```

A real project round-trip:

```powershell
python scripts/sg_build_driver.py sunset-gal
.\bin\sunset-gal.exe make my_novel
cd my_novel
# Edit script\main.py, ui\dialogue.json, and optional ui\main_page.json
# (optional) package the project (script -> game.pyd, art -> assets.rpa):
..\bin\sunset-gal.exe package .
# Run:
..\bin\run.exe .
```

To run the runtime against the demo:

```powershell
scripts\run.cmd ..\SunsetGal-code_example        # runs <repo>\bin\run.exe on the demo
# (double-clicking SunsetGal-code_example\run.exe also works)
```

Note: `run.exe` opens a real Win32 window and runs a 60 Hz script tick loop.
With a `ui/main_page.py` (or `ui/main_page.json`) present it shows the 5-button
title screen; the Python `sg_main` module drives the page and can hand control
to the story.

---

## 5. Environment quirks the build script handles for you

These were the things that bit during the initial scaffolding; the script encodes the fixes so the next dev doesn't re-hit them.

### 5.1 MSVC is mandatory (not MinGW)

`scripts/build.ps1` discovers Visual Studio via `vswhere.exe` (works for non-standard installs like `D:\VS_C++\`). If found, it runs `vcvars64.bat` inside `cmd.exe /c "… && set"` and copies the resulting env vars into the PowerShell process via `[System.Environment]::SetEnvironmentVariable(..., "Process")`. Result: `cl.exe` is on `PATH` for the rest of the script even though we never opened a Developer Command Prompt.

If neither VS nor `cl.exe` is found but `g++` exists, the script prints a precise error pointing at `https://aka.ms/vs/17/release/vs_BuildTools.exe` and bails.

### 5.2 VCPKG injection from vcvars is neutralized

`vcvars64.bat` silently sets `CMAKE_TOOLCHAIN_FILE` to VS's bundled vcpkg, which puts CMake into vcpkg *manifest* mode and demands a `builtin-baseline` in `vcpkg.json` (we don't have one — FetchContent is the default path here). The script stashes the user's pre-existing `VCPKG_ROOT` *before* activating vcvars, then `Remove-Item Env:CMAKE_TOOLCHAIN_FILE`, `VCPKG_ROOT`, `VCPKG_INSTALLED_DIR` after, and restores the user's `VCPKG_ROOT` only if they had set it explicitly.

### 5.3 CMake cache self-heal

If you ever switch generators (Ninja ↔ Visual Studio) or compilers (MinGW ↔ MSVC) the existing `build/CMakeCache.txt` will silently reuse the wrong cached values. The script detects three classes of mismatch and auto-clears `build/`:

1. `CMAKE_GENERATOR` differs from the resolved generator.
2. `CMAKE_CXX_COMPILER_ID` is not `MSVC`.
3. `CMAKE_CXX_COMPILER` path contains `msys` / `ucrt` / `mingw` (belt-and-suspenders; the ID line can be missing or oddly-formatted in half-built caches).

If you want to force a clean configure, use `python scripts/sg_build_driver.py run clean` (or `tests clean`).

### 5.4 spdlog uses external fmt

`engine/CMakeLists.txt` sets `SPDLOG_FMT_EXTERNAL=ON` *before* `find_package`/`FetchContent`. Without this, spdlog's bundled `spdlog/fmt/bundled/format.h` collides with the externally-fetched `fmt/format.h` when both appear in a single translation unit (e.g. `cli/src/commands.cpp`). Symptom is hundreds of `error C3861: “code_point_length_impl”: 找不到标识符`-style errors emanating from inside spdlog's `format.h`. Do **not** remove this line without first refactoring every `.cpp` to include either spdlog **or** fmt, never both.

### 5.5 `build.ps1` must be UTF-8-or-ASCII

This file contains some Chinese comments. PowerShell 5.1 reads it as the system code page (often GBK / 936). If the file is accidentally resaved as GBK, both `pwsh` and `powershell.exe` will throw `ParserError`. Keep it saved as UTF-8 with BOM, or use the `scripts/build.cmd` shim (which auto-picks between PowerShell 5.1 and 7+ and re-encodes args via `ExecutionPolicy Bypass`).

---

## 6. Conventions worth keeping

| Convention | Why it matters |
| --- | --- |
| **pImpl everywhere.** Every public class (`Application`, `Window`, `Renderer`, `AudioEngine`, etc.) declares `struct Impl; std::unique_ptr<Impl> impl_;`. Platform headers like `<windows.h>` never leak into `engine/include/**`. | Lets you replace the entire backend without recompiling downstream code. |
| **Headers are the contract.** All public functions return values, take parameters, and never throw across the C++/Python boundary. | When Phase 3 wires Python, the bindings will be mechanical (`pybind11::class_<Window>` wrapping the existing header). |
| **`namespace sunset`** for engine, **`namespace sunset::cli`** for CLI. | Avoids `std` collisions and makes tooling discover everything under one prefix. |
| **Stubs log via spdlog at `info`/`warn` level.** | Spdlog is spdlog, so when real implementations land they replace log calls in-place. The CLI prints user-facing messages via `fmt::print` (don't mix — spdlog goes to stderr, fmt goes to stdout, so they don't interfere). |
| **`TODO(phase-N)` comments are literal pointers to files.** | Search engine. A grep for `TODO(phase-2)` returns exactly the bodies Phase 2 is supposed to fill in. |
| **No third-party deps in `engine/` headers.** | `engine/include/sunset/**` may only include standard library headers + each other; fmt/spdlog are included **inside `.cpp` files only**. |
| **Project files & docs ship bilingual.** README + 中英对照 `.md` always. | Per the project owner's standing convention. |

---

## 7. Recommended next steps

Ordered by risk × value.

1. **(done — 2026-08-28)** Main page UI: configurable `ui/main_page.json`, `runtime/src/ui_geometry.h` hit-testing, hover cursor, 5-button default (start/continue/settings/load/quit). `--shot` regression PASS.
2. **(done — 2026-08-28)** Save/Load + Settings: replay-based `ScriptHost::replay_to()`, F5 quick-save, slot JSON persistence, `save/settings.json` for volume/text-speed/font-scale. Unit-tested in `tests/cpp/test_script_replay.cpp`.
2b. **(done — 2026-08-29)** Save management (P2): overwrite confirmation dialog (default No), Delete-key slot deletion (json + thumbnail) with confirm, F5 quick-save auto-rotation (fill empty → recycle oldest) + F9 load newest. Engine API in `persist.{h,cpp}` (`delete_slot` / `oldest_slot` / `choose_quick_slot`), unit-tested `[mgmt]`; dialogs in `runtime/src/main.cpp`; manual check `scripts/sg_p2_manual_check.bat`.
2c. **(done — 2026-08-29)** True crossfade (P2): `sg.transition("crossfade", dur, "new.png")` blends the OLD background out (α 1→0) while the NEW one fades in (0→1) — no black flash; without a target it falls back to a solid fade-to-black (back-compat). Engine `script_host.{h,cpp}` grows `fade_crossfade`/`fade_prev_bg`/`fade_new_bg` + accessors + `start_crossfade()` hook; `draw_scene` (`runtime/src/main.cpp`) draws both at `1-t`/`t` and skips the solid Phase-6 overlay; auto-advance/skip/`--shot` auto-advance are guarded by `!script.fade_active()`; unit-tested in `tests/cpp/test_transition.cpp` (`[xfade]`); verified headlessly via the `--crossfade` hook + `e_crossfade` scenario.
3. **(Interactive QA)** Click-test the **Settings** and **Load Slots** overlays end-to-end: adjust sliders, save, exit, reopen, verify values persist; create a save slot via F5, restart, use **继续** / **读档** to resume from the exact line.
4. **(Build hygiene)** Delete the stale `docs/MAINPAGE_HANDOVER.md` reference if a standalone doc is not desired; otherwise document the `ui/main_page.json` schema and settings JSON keys there.
5. **(Done)** SDF font baking; OGG/MP3/FLAC streaming via **Media Foundation** (not miniaudio); script flow control (`label`/`jump`); installer/packaging (`scripts/package_demo.py` + `packaging/SunsetGal-installer.nsi`); DPI adaptive UI; **author-config freedom** (`sg_project.json` `window`/`keys`/`auto_advance`/`font_size`, KeyBindings table, CLI flag > config > default); **player freedom** (`keys.skip`/`skip_hold` toggle+hold fast-forward, `keys.history` dialogue backlog with replay-based jump-back, read flags persist to `save/read_flags.json`).

Each phase should leave the engine in a buildable, runnable state.

---

## 8. Test surface

A Catch2 suite now lives at `tests/cpp/` (root CMakeLists wires `enable_testing()` +
`add_subdirectory(tests/cpp)`; run with `ctest` or `build\bin\sg_tests.exe`). It is
headless — no window / GPU / audio — so it runs anywhere.

- **Current coverage (2026-08-29):** 73 test cases / **717 assertions** PASS (Phase G3: `script_vars` + `menu(var=)` auto-record + replay rebuilds the var table + `sg.voice` command queue; Phase G2: `read_flags` + `ui_backlog` + `ui_keys` skip/skip_hold/history + Ctrl/Shift/Alt parsing; **jump() to a missing label** now runs to end + logs a warn instead of failing silently; **slot thumbnails** — `save_slot_thumbnail` writes a 480×270 PNG next to each slot JSON via `downscale_rgba` + WIC `encode_png`; `ui_strings` partial locales (nested shape) insert keys into a fresh table; **`encode_png` is COM-apartment-agnostic** — falls back to `COINIT_MULTITHREADED` on `RPC_E_CHANGED_MODE` so the runtime's MTA renderer thread can still call it; **P2 true crossfade** — `tests/cpp/test_transition.cpp` (`[xfade]`) drives the engine state machine end-to-end: `sg.transition("crossfade", dur, "new")` sets up old→new + commits new at t=1, `start_crossfade()` headless hook, and the no-target fallback to solid fade-to-black).
- **Packaging model (2026-08-29):** author `.py` compiles to a single loadable `game.pyd` (zipimport bytecode container); art packs to `assets.rpa` (SGRP). `sunset-gal package <dir>` drives this **without executing project code** (only compiles). Plaintext `.py` is the `--loose` dev fallback; runtime prefers `game.pyd` + `assets.rpa`, falls back to `.vpk`. See `docs/TECH_STACK.md`.
  - `test_vpk.cpp` — archive write/read round-trip, corrupt-header rejection, loose-mode fallback.
  - `test_ui_geometry.cpp` — main-page + dialogue hit-testing geometry shared via `runtime/src/ui_geometry.h`.
  - `test_script_replay.cpp` — `ScriptHost::replay_to()` restores a generator coroutine using recorded menu choices.
  - `test_save_load.cpp` — `sunset::persist` (settings round-trip + clamping, slot save/load, `newest_slot`, **P2 slot management**: `delete_slot` / `oldest_slot` / `choose_quick_slot` `[mgmt]`). Pure file I/O, no window.
  - `test_demo_integration.cpp` — a demo-shaped script (non-pausing `background`/`show`/`play_bgm` yields + `say`/`menu`/`fade_out`/`end`) saved in one session and restored in a fresh host; proves the replay engine survives the full demo interaction surface. (Hosts must live in separate scopes — two live `ScriptHost` share the global embedded Python and SIGSEGV.)
  - `test_transition.cpp` — P2 true crossfade (`[xfade]`): `sg.transition("crossfade", dur, "new")` blends old→new and commits `new` at completion; `ScriptHost::start_crossfade()` headless hook mirrors the path; a crossfade without a target falls back to a solid fade-to-black. Pure logic, no window.
- Running `sg_tests.exe` on a fresh machine: copy `python310.dll` next to the binary and set
  `PYTHONHOME` to a Python 3.10 install (e.g. `C:\Users\...\Python310`) because the replay test
  calls `script.init()`. The shipped game doesn't need this — the runtime carries its own
  `python/` bundle (see "Self-contained Python distribution" below). Also build **Release**:
  Debug links the missing `python310_d.lib`.
- Use Catch2 via FetchContent (already the project pattern). Don't pull in GoogleTest
  unless you have a strong reason — its CMake setup is heavier.

---

## 9. Known cosmetic nits (not bugs)

- The line `SunsetGal CLI (sunset-gal) — 2D Visual Novel engine toolchain` in `commands.cpp` has an em-dash (`—`). On a Windows console with non-UTF-8 codepage it prints as `鈥?`. Functionally fine, output is correct ASCII if you set `chcp 65001`. Either replace with `-` or add a BOM to `commands.cpp`. (Also produces one of the `C4819` warnings — see top of this document.)
- `Window::poll_events()` will spin forever on a window without a message pump if `should_close()` never becomes true (i.e. user can't close the window with the X button). The main loop sees `should_close()` change inside `WM_CLOSE`, so this is only a hazard if you block inside `poll_events()`.
- The MSVC warnings `C4819` (≈3 warnings per `.cpp`/`.h` that uses non-CP936 chars in comments) are noise, not errors. `/utf-8` is already passed on engine/test targets where it matters.

---

## 10. Self-contained Python distribution (Phase 11)

The engine links the exact `python310.dll` it was built against (embedded C ABI), but it
no longer requires players to have Python 3.10 installed.

- `scripts/bundle_python.py` copies `python310.dll` + a curated `Lib/` from the developer's
  Python 3.10 install into `runtime/python/` (~21 MB).
- The runtime boot loader (`runtime/src/main.cpp`) searches for `python310.dll` in this
  order and sets `PYTHONHOME` to the chosen directory **before** `Py_Initialize()`:
  1. `<exedir>/python/` (shipped bundle)
  2. `<exedir>/` (loose dll next to the exe)
  3. `SG_PYTHON_DLL_DIR` (build-time fallback for the developer machine)
- `sg_build.cmd` and `scripts/sg_build_driver.py` automatically copy `runtime/python/` next
  to `run.exe` / `SunsetGal.exe` when the bundle exists.
- Verified: `run.exe --shot` boots and logs `[Python] using Python bundle at ...`,
  and Python 3.10.11 initializes without touching the host Python install.
- Build-time Python detection remains open-ended: `find_package(Python3 COMPONENTS Development)`
  has no upper version cap, so the engine can be built with Python 3.10/3.11/3.12 on the
  development machine. The shipped runtime is pinned to 3.10 for ABI stability.

## 11. Pointers / contacts

- Project owner: see workspace memory `D:\项目\SunsetGal\.workbuddy\memory\MEMORY.md` for context on the two parallel projects (SunsetGal + GalStudy).
- Build environment used during initial scaffolding:
  - Visual Studio 17 2022 Build Tools at **`D:\VS_C++`** (non-standard path; vswhere finds it)
  - MSVC toolset **14.51.36231** (i.e. VS 17 14.5)
  - Windows 10 / 11 SDK (default with the Build Tools install)
  - MSYS2 / MinGW **also installed but irrelevant** (and the build script explicitly rejects it)
  - Ninja (auto-detected; with `where ninja` returning the MSYS2 `ninja.exe` — MSVC's own ninja is also fine)

If `where ninja` returns the MSYS2 path, the build still works because vcvars puts MSVC's tool dir at the front of `PATH`, and `ninja.exe` doesn't care which C++ compiler it invokes.

— end of HANDOVER —
