# SunsetGal

> A Windows-native 2D Visual Novel engine — Ren'Py reimagined with modern graphics, native performance, and unrestricted UI customization.

[![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11-0078d4)](#)
[![Language](https://img.shields.io/badge/core-C%2B%2B23-blue)](#)
[![Scripting](https://img.shields.io/badge/scripting-Python%203.10%2B-3776ab)](#)
[![Graphics](https://img.shields.io/badge/graphics-DirectX%2012-005a9e)](#)
[![Status](https://img.shields.io/badge/status-pre--prototype-orange)](#)

---

## Overview

**SunsetGal** is a custom 2D visual novel (VN) engine built specifically for the Windows platform. It is designed as a modern, high-performance alternative to [Ren'Py](https://www.renpy.org/) — combining a Python scripting layer for ease of use with a C++ core for raw computational power.

The engine targets creators and studios who need:
- Smooth, frame-perfect playback on a wide range of Windows hardware.
- Deep, unconstrained control over the user interface.
- A lightweight, readable scripting language for narrative logic.
- A clean build pipeline that produces a self-contained `run.exe` for end users.

---

## Project Status

✅ **Phases 1–6 complete**; main-page UI + save/load + multi-character layered scenes added on top of Phase 5.

- ✅ Win32 window, message pump, DPI-aware sizing hooks
- ✅ `Application` orchestration with pImpl subsystems
- ✅ CMake + FetchContent build system (`fmt` + `spdlog`)
- ✅ `sunset-gal` CLI: `make`, `package` (zip/cython), `run`, `info`, `list`, `clean`, `check`, `version`, `help`
- ✅ Default project template (`templates/default_project/`)
- ✅ **Phase 2 — DX12 rendering pipeline** (texture, font, 9-slice UI, GPU capture)
- ✅ **Phase 3 — Embedded Python 3.10 scripting** (`sg` module, generator coroutines)
- ✅ **Phase 4 — XAudio2 audio + SGVK .vpk packaging**
- ✅ **Phase 5 — Tests, crash dumps, mouse input**
- ✅ **Phase 9 — Dialogue typewriter streaming** (`--text-speed`, UTF-8 code-point safe)
- ✅ **Main page UI** — configurable title screen via `ui/main_page.json` (5-button default, with **继续游戏** resume when a save exists)
- ✅ **Save/Load + Settings** — replay-based checkpoints, F5/F9 quick-save/load + toast, slot **thumbnails** (480×270 PNG, captured at save time), `save/settings.json` (volume, text-speed, font-scale, **skip_mode**)
- ✅ **Pause menu** — Esc toggles a frozen overlay (resume / save / load / settings / title / quit)
- ✅ **Author-config freedom** — `sg_project.json` `window`/`keys`/`auto_advance`/`font_size`/`ui_strings`/`slot_bg_color` (CLI flag > config > code default)
- ✅ **Player freedom** — `keys.skip` (toggle, default Tab) + `keys.skip_hold` (Ctrl) fast-forward read lines, auto-stops at the first unread one; `keys.history` (default H) opens the dialogue backlog with replay-based jump-back to any line; read flags persist to `save/read_flags.json`
- ✅ **Script variables + branching** — `sg.set_var/get_var` engine table; `sg.menu(var=name)` auto-records the chosen index on replay; rewind / load rebuilds the table deterministically
- ✅ **Voice channel** — `sg.voice(path)` plays voice lines on a dedicated audio bus (replaces the previous clip on each new call)
- ✅ **CLI check** — `sunset-gal check <dir>` static validation (manifest schema, Python `ast.parse`, resource-reference scan for `background`/`show`/`play_bgm`/`play_sfx`/`voice`)
- ✅ **Phase 6 — Multi-character layered scenes** — named character slots via `sg.char(name, path, x, y, h, scale, z)` with depth `z` for back-to-front layering; `sg.set_expression(name, path)` swaps a slot's sprite, `sg.anim(name, frames, fps, loop)` plays frame animation (auto-advances in `tick`, freezes on pause), `sg.set_tint(name, r, g, b, a)` tints a slot, `sg.move_character(name, **kwargs)` repositions, `sg.hide(name)` / `sg.clear_characters()` remove slots. The runtime draws every visible slot back-to-front with a per-slot texture cache and tint. `sg.show` is retained as a thin wrapper over slot `"main"`.
- ✅ Catch2 unit tests (**717 assertions, 73 test cases**)
- ✅ SDF font baking; ✅ OGG/MP3/FLAC streaming (via Media Foundation, zero third-party deps); ✅ DPI adaptive UI

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the full module / threading / tooling notes.

---

## Key Features

| Pillar | Description |
| --- | --- |
| **Performance-first** | Native DirectX 12 rendering with hand-rolled descriptor heaps and a ring-buffer allocator. Multi-threaded architecture splits logic (60 Hz tick) from rendering (free refresh) to eliminate stalls. |
| **Unlimited customization** | Dialog boxes, UI components, and TTF fonts are fully controlled by the user through **JSON + Python**. No locked-in style, no forced templates. |
| **Out-of-the-box workflow** | Ships a CLI tool (`make` / `package` / `run` / `info` / `list` / `clean` / `version` / `help`) for project scaffolding, asset + script packaging, and project inspection. End users simply double-click `run.exe` to play. |
| **Lightweight scripting** | Authors write narrative logic in Python; performance-critical paths are handled by the C++ engine, keeping the learning curve low. |

---

## Technical Architecture

| Layer | Choice |
| --- | --- |
| **Language** | C++23 (engine core) + Python 3.10+ (scripting layer) |
| **Graphics** | DirectX 12 (manual descriptor heaps, ring-buffer command lists) |
| **Typography** | DirectWrite (direct TTF loading, SDF rendering) |
| **Audio** | XAudio2 + miniaudio (streamed decoding) |
| **Windowing** | Raw Win32 window, full DPI scaling support |
| **Packaging** | Author `.py` → compiled `game.pyd` (zipimport container); art → `assets.rpa` (SGRP). Legacy `.vpk` still readable. See `docs/TECH_STACK.md`. |
| **Toolchain** | CLI commands: `make` / `package` / `run` / `info` / `list` / `clean` / `version` / `help` (`build` deprecated → `package`) |

---

## Development Roadmap (actual progress)

| Phase | Duration | Status | Key Deliverables |
| --- | --- | --- | --- |
| **1. Prototype** | 1 month | ✅ Complete | Win32 window, CMake build system, CLI tool, project template. |
| **2. Core Rendering** | 2 months | ✅ Complete | DX12 pipeline, DirectWrite fonts, WIC decode, 9-slice UI, GPU capture. |
| **3. Scripting Integration** | 1 month | ✅ Complete | Embedded Python 3.10, `sg` module, generator coroutines, keyboard/mouse input. |
| **4. Audio & Packaging** | 1 month | ✅ Complete | XAudio2 playback, WAVE decode, SGVK .vpk encryption, CLI `build` packager. |
| **5. Test & Polish** | 1 month | ✅ Complete | Catch2 tests (**717/717 PASS**, 73 cases), MiniDump crash handler, mouse input, `--crash-test`. |
| **9. Dialogue Streaming** | — | ✅ Complete | Typewriter text with `--text-speed`, UTF-8 code-point safe streaming. |
| **Main Page & Save/Load** | — | ✅ Complete | Configurable title screen (`ui/main_page.json`), replay-based save/load with slot thumbnails, settings storage. |
| **6. Multi-character scenes** | — | ✅ Complete | Named character slots with depth layering (`sg.char`/`sg.hide`/`sg.clear_characters`), expression swap (`sg.set_expression`), frame animation (`sg.anim`/`sg.stop_anim`), per-slot tint (`sg.set_tint`) + scale; runtime draws all slots back-to-front with per-slot texture cache. |

---

## Risks & Mitigation

| Risk | Mitigation |
| --- | --- |
| **Steep DX12 learning curve** | Assign an experienced graphics programmer; pre-research third-party samples and reference designs. |
| **Python GIL vs. multithreading** | Strict thread separation; the C++ render thread never holds the GIL. |
| **Audio decoding hitches** | Dedicated audio thread with a ring buffer to keep playback off the main loop. |
| **User-side customization complexity** | Ship a default theme and comprehensive docs to flatten the on-ramp. |

---

## Deliverables

- **Engine SDK** — headers, libraries, `dxc` compiler, template project.
- **`run.exe`** — rename-friendly, contains the full runtime.
- **CLI tool** — `sunset-gal.exe`.
- **User manual & API reference** — PDF + HTML.

---

## Requirements

- **Personnel**: 2 C++ engineers (1 with solid DX12 experience), 1 QA engineer.
- **Hardware**: Windows development workstation with a DirectX 12-capable GPU.

---

## Repository Layout

```
SunsetGal/
├── CMakeLists.txt           # top-level CMake (C++23, options, subdirs)
├── vcpkg.json               # fmt + spdlog (python3 added in Phase 3)
├── engine/                  # C++23 engine core (static library)
│   ├── include/sunset/      # public headers
│   └── src/                 # implementation (core + module stubs)
├── cli/                     # sunset-gal.exe (make / package / run / info / list / clean / check / ...)
├── runtime/                 # run.exe (boots engine on a project dir)
├── scripts/                 # sg_build_driver.py (single build entry) + packagers
├── templates/
│   └── default_project/     # scaffolded by `sunset-gal make`
├── docs/                    # ARCHITECTURE / AUTHORING / HANDOVER / TECH_STACK
└── sg_build.cmd|.ps1|tests.cmd  # thin forwards to scripts/sg_build_driver.py
```

## Build & Run

### Required: MSVC + Windows SDK

SunsetGal links **DX12, DirectWrite, and XAudio2** — Microsoft-only APIs. **MinGW / GCC cannot build this project** (no headers, no import libs). The build script detects VS via `vswhere` and auto-activates `vcvars64.bat` so `cl.exe` is on PATH.

Install one of:

| Option | Size | Notes |
| --- | --- | --- |
| **Visual Studio 2022 Build Tools** | ~3 GB | CLI-only, recommended. https://aka.ms/vs/17/release/vs_BuildTools.exe — select **"Desktop development with C++"** workload. |
| **Visual Studio 2022 Community** | ~5 GB | Full IDE, free for individual use. https://visualstudio.microsoft.com/downloads/ |

Both install the **MSVC v143** toolset and the **Windows 10/11 SDK** needed for DX12 + DirectWrite + XAudio2.

### Optional: Ninja (faster builds)

```powershell
winget install Ninja-build.Ninja
```

### Optional: vcpkg

`vcpkg` is supported as a fast path for `fmt` + `spdlog`. **Not required** — `engine/CMakeLists.txt` falls back to CMake `FetchContent` (downloads from GitHub on first configure, then cached under `build/_deps`). Set `VCPKG_ROOT` to use vcpkg when available.

### Build commands

The canonical, self-contained build entry point is **`scripts/sg_build_driver.py`**.
It sets the MSVC / Windows SDK / Python environment itself (no "Developer
Command Prompt" needed), builds into the pure-ASCII dir **`D:\SGbuild`** (a CJK
build dir breaks CMake's FetchContent step under the GBK console codepage), and
deploys `run.exe` + `python310.dll` + `sunset-gal.exe` to `<repo>\bin` and to
`..\SunsetGal-code_example` (the demo folder you double-click).

```powershell
# From the repo root, in any Windows terminal:
python scripts/sg_build_driver.py run            # build run.exe + deploy (fast, incremental)
python scripts/sg_build_driver.py run clean      # wipe D:\SGbuild and rebuild from scratch
python scripts/sg_build_driver.py sunset-gal     # build the sunset-gal CLI tool
python scripts/sg_build_driver.py tests          # build + run the Catch2 suite (first build fetches Catch2)
```

> `run` / `sunset-gal` builds are **Release** and link the shipped release
> `python310.lib`. A Debug build would require the absent `python310_d.lib`.
> `tests` enables `SG_BUILD_TESTS=ON`, which fetches Catch2 on the first
> configure — that initial download is slow; later builds are incremental.

### Run the demo

```powershell
# Double-click the demo's run.exe, or launch it from the repo root:
scripts\run.cmd ..\SunsetGal-code_example          # runs <repo>\bin\run.exe on the demo
.\bin\run.exe ..\SunsetGal-code_example           # equivalent, explicit path

# Headless screenshot (no window stays open) — useful for verification:
.\bin\run.exe ..\SunsetGal-code_example --loose --shot out.png --frames 5
```

`run.exe` accepts an optional `project_dir` argument; with none it uses the
current directory, then its own directory (so double-clicking
`SunsetGal-code_example\run.exe` just works).

### Debug options

`run.exe` (and `sunset-gal run`, which forwards them) supports a set of
debugging flags for engine development and troubleshooting:

| Flag | Effect |
| --- | --- |
| `--debug` | Show a live on-screen HUD (FPS, run mode, current script step, speaker/line, background/character, script variables, audio/skip state). Press **F3** at any time to toggle the HUD on/off. |
| `--log-level <L>` | Set log verbosity: `trace` \| `debug` \| `info` \| `warn` \| `error` (default `info`). |
| `-v`, `--verbose` | Shorthand for `--log-level debug`. |
| `--no-audio` | Mute all audio (BGM / SFX / voice) — handy when debugging without sound or on machines without an audio device. |
| `--trace` | Log every new script step (step index, speaker, line, background, character) to the console as it appears. |
| `--start-mode save\|load` | Force-open the save or load slot picker on startup (skip the title screen). Pair with `--shot` for headless verification of the thumbnail grid. |
| `--auto-quick-save` | On the first Story frame, auto-save to slot 1 (F5 equivalent). Headless: generates a real `save/slot_1.png` thumbnail without GUI key injection. |

```powershell
# Live debug HUD while playing the demo:
.\bin\run.exe ..\SunsetGal-code_example --debug
# Verbose logs + script-step tracing, no audio:
.\bin\run.exe ..\SunsetGal-code_example --verbose --trace --no-audio
# Headless: capture the load-picker grid (verifies slot thumbnails render):
.\bin\run.exe ..\SunsetGal-code_example --start-mode load --shot out.png --frames 3
# Headless: quick-save to slot 1 + generate slot_1.png thumbnail:
.\bin\run.exe ..\SunsetGal-code_example --auto-quick-save --shot out.png --frames 3
```

### Headless UI regression / 无头 UI 回归

The deterministic hooks above are wrapped in a one-command regression script
that asserts real artifacts (thumbnail pipeline, slot grids, pause overlay,
archive health) against the **shipped demo deployment** — no GUI key
injection needed:

```powershell
python scripts/sg_build_driver.py verify-ui   # = python scripts/sg_verify_ui.py
```

Scenarios / 场景：
- `a_story` — `--auto-quick-save --shot`: asserts `save/slot_1.png` is written
  (480×270), the `wrote thumbnail for slot 1` log, story screenshot size/aspect,
  and dialogue-text visibility (`[Verify] VISIBLE`).
- `b_save_grid` / `c_load_grid` — `--start-mode save|load --shot`: slot-picker
  grids render (size matches the engine's own report; content is non-trivial).
- `d_pause` — `--pause --shot`: pause overlay renders (regression guard for the
  hover-vs-keyboard / last-input-device fix).

The demo `save/` dir is snapshotted before the run and restored afterwards.
Screenshots + logs land in `D:\SGbuild\verify_ui_out`. A failing scenario is
retried once (transient bundle-discovery hiccups are reported as soft
warnings, not failures). Exit code 0 = all hard assertions pass.

中文摘要：`verify-ui` 目标把 `--auto-quick-save` / `--start-mode save|load` /
`--pause` 三个确定性钩子固化为回归脚本 `scripts/sg_verify_ui.py`，对
**已部署的 demo** 断言真实产物：存档缩略图（480×270）与写入日志、存档/读档
网格、暂停界面、资源包健康。运行前后自动快照并还原 demo 的 `save/` 目录，
产物（截图+日志）输出到 `D:\SGbuild\verify_ui_out`；失败场景自动重试一次，
退出码 0 表示全部硬断言通过。

### Save management (P2) / 存档管理增强

Slots can be deleted and overwritten safely, and quick-save rotates
automatically — all driven by replay-based checkpoints (see Save/Load above).

- **Overwrite confirm** — saving to an *occupied* slot opens a `覆盖存档 槽 N ?`
  / "Overwrite Slot N?" dialog (←/→ or ↑/↓ to choose, Enter to confirm,
  Esc to cancel). Saving to an empty slot writes immediately (no prompt).
- **Delete** — in either the Load or Save picker, press **Delete** on an
  *occupied* slot to open a `删除存档 槽 N ?` / "Delete Slot N?" confirm
  dialog. Confirming removes both `save/slot_<N>.json` and its thumbnail.
  The dialog always defaults to **No** so a stray Enter can't wipe a save.
- **Quick-save rotation (auto)** — `F5` writes to the lowest *empty* slot
  first, then recycles the **oldest** slot once every slot is full (a 9-slot
  ring buffer). `F9` quick-loads the **newest** slot, so "most recent 9
  saves" stays consistent. (The `--auto-quick-save` headless hook still
  targets slot 1 for deterministic thumbnail generation.)

Bindings (override via `"keys"` in `sg_project.json`; defaults below):

| Action | Default key |
| --- | --- |
| Quick save (rotating) | `F5` |
| Quick load (newest) | *(unbound)* |
| Delete slot (in picker) | `Delete` |

Unit-tested headlessly in `tests/cpp/test_save_load.cpp` (`[mgmt]`):
`delete_slot`, `oldest_slot`, `choose_quick_slot`. Interactive dialogs are
covered by `scripts/sg_p2_manual_check.bat` (manual desktop pass).

中文摘要：存档管理增强——覆盖已有槽位时弹出确认对话框（默认选中"取消"，
防止误触覆盖）；在读档/存档界面按 **Delete** 删除已有槽位（同样需确认，
同时删除 json 与缩略图）；F5 快速存档优先写入最低空槽位，满 9 个后自动
覆写最旧槽位（环形缓冲），F9 读回最新槽位。键位可在 `sg_project.json`
的 `keys` 中通过 `delete_slot` 覆盖。引擎逻辑由 `test_save_load.cpp`
的 `[mgmt]` 用例单测，交互对话框由 `sg_p2_manual_check.bat` 手动验证。

### True crossfade (P2) / 真·背景交叉淡入淡出

`sg.transition("crossfade", duration, "new.png")` now performs a **real**
crossfade: the current background fades **out** (α 1→0) while the target
background fades **in** (0→1) — there is no black flash in between. Call it
with no target and it falls back to the old solid fade-to-black (so existing
scripts keep working).

```python
def main():
    sg.background("room.png")
    yield sg.say("n", "We step inside.")
    yield sg.transition("crossfade", 1.2, "hall.png")   # room -> hall, no black
    yield sg.say("n", "A different place.")
```

How it works: the engine records the old background (`fade_prev_bg`) and the
incoming one (`fade_new_bg`), advances a 0→1 progress, commits the new
background at completion, and the runtime draws both simultaneously (old at
`1 - t`, new at `t`). Auto-advance / skip / the `--shot` auto-advance are all
guarded so an in-progress crossfade is never cut short.

- **Headless verification** — `run.exe --crossfade` plays `assets/bg/BG.jpg →
  assets/ui/title.png` at story start; `scripts/sg_verify_ui.py` scenario
  `e_crossfade` asserts the blended mid-frame differs from the pre-blend frame.
- **Engine unit tests** — `tests/cpp/test_transition.cpp` (`[xfade]`) drives the
  state machine end-to-end (crossfade commits the new bg; `start_crossfade()`
  hook; no-target fallback to fade-to-black).

中文摘要：场景过渡 `sg.transition("crossfade", 时长, "新背景.png")` 升级为
**真·交叉淡入淡出**——旧背景淡出（α 1→0）的同时新背景淡入（0→1），中间
不再闪黑。省略目标背景时回退为旧式的淡到黑（兼容既有脚本）。引擎记录
`fade_prev_bg`/`fade_new_bg` 并在结束时提交新背景，运行时同时绘制两张背景
（旧 `1-t`、新 `t`）；自动推进/跳过/`--shot` 自动推进均做了保护，不会打断
进行中的过渡。可用 `run.exe --crossfade` 与 `sg_verify_ui.py` 的 `e_crossfade`
 场景做无头验证，逻辑由 `test_transition.cpp` 的 `[xfade]` 用例覆盖。

### Multi-character layered scenes (Phase 6) / 多角色分层场景

Before Phase 6 the engine supported exactly **one** character sprite (`sg.show` /
`sg.hide`). Phase 6 generalizes this to **named slots** layered by a depth `z`
(back-to-front), each with its own position, scale, tint, expression, and frame
animation — so two or more characters can share the screen, and a single
character can change pose or wave without re-`show`-ing.

```python
def main():
    sg.background("room.png")

    # 角色 A：后排 (z=0)
    sg.char("mei", "mei_idle.png", x=0.22, h=0.9, z=0)
    yield sg.say("梅", "你来了。")

    # 角色 B：前排 (z=1) —— 同屏分层
    sg.char("lin", "lin_idle.png", x=0.62, h=0.9, z=1)
    yield sg.say("言", "我占好位置了。")

    # 表情切换：换一张立绘
    sg.set_expression("mei", "mei_smile.png")
    yield sg.say("梅", "（笑）")

    # 逐帧动画：lin 挥手 (两张帧图循环)
    sg.anim("lin", ["lin_a.png", "lin_b.png"], fps=4, loop=True)
    yield sg.wait(2.0)
    sg.stop_anim("lin")

    # 着色：给 lin 一点暖调
    sg.set_tint("lin", r=1.0, g=0.85, b=0.8)
    yield sg.say("言", "（被晚霞染暖了些）")

    sg.hide("lin")                 # 只隐藏 lin，mei 仍在
    yield sg.say("梅", "……安静也挺好。")

    sg.clear_characters()          # 清空全部角色
    sg.end()
```

How it works: the script host keeps a `std::map<std::string, CharSprite>`
`chars_` keyed by slot name. `sg.show` is now a thin wrapper that writes slot
`"main"` (so legacy scripts keep working). `characters()` returns only visible
slots with a non-empty path, **sorted by `z` ascending**; the runtime draws each
through a per-slot texture cache (`char_tex_`) and applies the slot tint via the
existing `draw_texture(tex, x, y, w, h, Color)` overload. Frame animation
advances inside `ScriptHost::tick(dt)` using `anim_fps`, so it **freezes
automatically when the game is paused** (no `tick` while paused). All slot
state is plain engine state, so save/load and replay rebuild it deterministically.

- **Headless verification** — `run.exe <project> --auto-quick-save --shot out.png
  --frames N` captures a Story frame; the multi-character demo at
  `../SunsetGal-code_example` exercises every slot API above.
- **Backward compatibility** — `sg.show` / `sg.hide` / `sg.set_character_pos`
  still target slot `"main"`; existing scripts need no changes.

中文摘要：Phase 6 把"单立绘"升级为**命名角色槽**——按深度 `z` 从后往前分层，
每槽独立位置 / 缩放 / 着色 / 表情 / 逐帧动画，支持多角色同屏与单人换姿。`sg.show`
现在只是写入名为 `"main"` 的槽（旧脚本无需改动）。`characters()` 返回可见且
有图的非空槽、按 `z` 升序；运行时逐槽走独立纹理缓存 `char_tex_` 并用
`draw_texture(..., Color)` 叠加槽着色。逐帧动画在 `tick(dt)` 内按 `anim_fps`
推进，因此**暂停时自动冻结**（暂停不调用 `tick`）。槽状态均为引擎普通状态，
存档/读档/重放会确定性重建。无头可用 `--auto-quick-save --shot` 验证；
`../SunsetGal-code_example` 演示了上述全部槽 API。

### Scaffold a new project

```powershell
python scripts/sg_build_driver.py sunset-gal     # build the CLI first
.\bin\sunset-gal.exe make my_novel               # scaffold my_novel/ from the template
# Then edit my_novel/script/main.py (real Python — see docs/AUTHORING.md),
# my_novel/ui/dialogue.json, and my_novel/ui/main_page.json, then run:
.\bin\run.exe my_novel
```

## Authoring with Python

SunsetGal scripts are **real `.py` files** (`my_novel/script/main.py`). The engine embeds
CPython 3.10 and injects a native `sg` module; you write narrative logic as a generator
`main()` that `yield`s interaction objects:

```python
def main():
    sg.background("assets/bg/room.jpg")
    sg.show("assets/character/heroine.png", x=0.06, h=0.72)
    yield sg.say("旁白", "你好，世界。")
    choice = yield sg.menu("去哪里？", ["图书馆", "天台"])
    if choice == 0:
        yield sg.say("旁白", "图书馆很安静。")
    sg.end()
```

- Every project created by `sunset-gal make` now ships `sg.pyi` — a type stub that gives
  your editor autocomplete and type hints for the full `sg` API.
- Full authoring syntax, API reference, and project layout are documented in
  `docs/AUTHORING.md`.
- The runtime inserts the script directory into `sys.path`, so `import my_module` works.
- Scripts are saved/loaded via replay (the engine records `step` + `choice_path` and
  replays from the top), avoiding the fragility of pickling a live generator coroutine.

## Self-contained Python distribution

SunsetGal now ships a self-contained `python/` bundle so the game does **not** require
players to install Python. The runtime boot loader searches for `python310.dll` in this
order:

1. `<exedir>/python/` — shipped bundle (recommended for distribution).
2. `<exedir>/` — loose `python310.dll` next to the executable.
3. `SG_PYTHON_DLL_DIR` — build-time fallback used during engine development.

To build the bundle from the developer's Python 3.10 install:

```powershell
python scripts/bundle_python.py        # -> runtime/python/ (~21 MB)
```

The build/deploy scripts (`sg_build.cmd`, `scripts/sg_build_driver.py`) automatically copy
`runtime/python/` next to `run.exe` / `SunsetGal.exe` when it exists. Because the engine
links the exact `python310.dll` it was built against, the bundle pins CPython 3.10 at
runtime; authored scripts run on the 3.10 standard library.

## Quick Start

```powershell
# Build the CLI tool, then scaffold a project
python scripts/sg_build_driver.py sunset-gal
.\bin\sunset-gal.exe make my_novel

# Edit
#   my_novel/script/main.py     (Python narrative logic)
#   my_novel/ui/dialogue.json   (dialog box + font styling)
#   my_novel/ui/main_page.json  # optional title screen

# (optional) Package the project (script → game.pyd, art → assets.rpa)
.\bin\sunset-gal.exe package my_novel

# Run
.\bin\run.exe my_novel
```

---

## One-line Takeaway

> A high-risk, high-reward in-house engine. If it lands, SunsetGal will offer a more modern stack and far greater UI flexibility than Ren'Py — purpose-built for VN projects that refuse to compromise on performance or visual identity.
