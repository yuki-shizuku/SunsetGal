# SunsetGal Architecture (Working Draft)

> Living document. Updated as the engine takes shape.

## High-level

```
+--------------------------------------------------------------+
|                       Application                            |
|  +-----------+   +-----------+   +-----------+               |
|  |  Window   |   | Renderer  |   |   Audio   |   ...         |
|  +-----------+   +-----------+   +-----------+               |
+--------------------------------------------------------------+
                            |
                            v
+--------------------------------------------------------------+
|   Script Layer (embedded Python 3.10+, label/menu/show)      |
+--------------------------------------------------------------+
                            |
                            v
+--------------------------------------------------------------+
|          Engine Core (C++23, pImpl subsystems)               |
+--------------------------------------------------------------+
```

## Modules

| Module     | Responsibility                                                | Phase |
| ---------- | ------------------------------------------------------------- | ----- |
| `core`     | Application lifecycle, Win32 window, message loop             | 1     |
| `render`   | DX12 device, swap chain, descriptor ring pool, draw list      | 2     |
| `font`     | DirectWrite + grayscale alpha atlas (SDF deferred)            | 2     |
| `ui`       | 9-slice widgets, dialogue box, menu, configurable title screen | 2+    |
| `script`   | Embedded Python 3.10, `sg` module (`log/background/show/char/hide/set_expression/anim/set_tint/say/menu/end`), generator coroutines, replay-based save/load, label/jump/call/ret flow control | 3+    |
| `audio`    | XAudio2 + RIFF/WAVE decode (streamed codecs deferred)           | 4     |
| `resource` | `.vpk` archive (encrypted), asset mount point                 | 4     |
| `cli`      | `sunset-gal` toolchain: make / build / run / version / help     | 1+    |
| `runtime`  | `run.exe` host: project boot, main loop, settings/save/load overlays | 1+    |

## Threading model

- **Main thread** — window messages, script tick (~60 Hz), draw list assembly.
- **Render thread** — command list recording, present.
- **Audio thread** — streamed decode + submit to XAudio2 (ring buffer).
- The Python GIL is **never** held by C++ render/audio threads.

## Tooling

- **Build**: CMake ≥ 3.25, C++23, MSVC v143 (or clang-cl).
- **Deps**:  vcpkg — `fmt`, `spdlog`. `Python3` is resolved via CMake and embedded in `sg_engine`.
- **CLI**:   `sunset-gal.exe` (`make`/`package`/`run`/`info`/`list`/`clean`/`version`/`help`)
  scaffolds a project, compiles author `.py` → `game.pyd` and `assets` → `assets.rpa`
  (`package`, optional `--method cython`), launches `run.exe`, inspects and cleans
  generated artifacts. Legacy `build` forwards to `package` with a deprecation warning.
  Packaging policy in [`docs/TECH_STACK.md`](./TECH_STACK.md).
- **Helper**: `scripts/sg_build_driver.py` — the single configure+build+deploy entry
  (root `sg_build.cmd`/`.ps1`/`sg_build_tests.cmd` are thin forwards).
- **Authoring**: `docs/AUTHORING.md` + `templates/default_project/sg.pyi` define the `sg` Python API.
- **Distribution**: `scripts/bundle_python.py` builds a self-contained `runtime/python/` bundle
  (CPython 3.10) that deploys next to `run.exe`; no host Python install needed at runtime.
- **Packaging policy**: the three hard constraints — no author Python at create/package; author `.py`
  → `game.pyd`; art → `assets.rpa` — are formalized in [`docs/TECH_STACK.md`](./TECH_STACK.md).

## Current state (Phases 1–5 complete; main-page UI + save/load added)

### Done (2026-08-27)

- ✅ Phase 1 chassis: Win32 window, `Application` pImpl, CMake + vcpkg, CLI `make`, default template.
- ✅ `render::Renderer` — full DX12 implementation (`engine/src/render/renderer.cpp`).
  - Device + `FLIP_DISCARD` swap chain (3 buffers, optional tearing via `IDXGIFactory5`).
  - Command queue / allocator / list pool (per-frame ring) + fence sync.
  - GPU-visible descriptor heap: RTV(3) + SRV(1024). CBV via `SetGraphicsRootConstantBufferView` (no heap).
  - Root signature (CBV b0 viewport + SRV table t0 + static linear-clamp sampler).
  - Two PSOs: `ps_texture` (RGBA tex) and `ps_text` (R8 alpha atlas).
  - Dynamic vertex-buffer ring (3 × 8192 quads), batched by `(PSO, texture)` with painter's-order preserved.
  - Image decode via WIC (PNG / JPEG / BMP / TIFF). Async upload queue (in-frame flush + init-time `submit_immediate`).
  - 9-slice UI, rotation, tinted draw, `draw_rect` (1×1 white tex + tint).
  - `capture_frame` — DX12 readback to a packed RGBA8 buffer (verification / screenshots).
  - `resize` — swap chain + RTV rebuild on window size change.
  - `d3d12_helpers.h` — vendored CD3DX12 replacement (new Windows SDKs ship without `d3dx12.h`).
- ✅ `font::FontRenderer` — DirectWrite + grayscale alpha atlases (`engine/src/font/font_renderer.cpp`).
  - System font collection + TTF/OTF file loading; defaults to "Microsoft YaHei".
  - `IDWriteGlyphRunAnalysis` with `DWRITE_RENDERING_MODE_NATURAL` + `DWRITE_TEXTURE_ALIASED_1x1` (DPI-independent grayscale raster; `OUTLINE` is rejected by this SDK).
  - 1024×1024 atlases grow on demand; lazy glyph cache; eager pre-rasterization before upload.
- ✅ `core::Window` — per-monitor DPI awareness (V2) + keyboard event queue (`key_pressed`).
- ✅ `Application` — main loop drives `renderer.resize()`, binds FontRenderer, embeds Python.
- ✅ CLI version set to 0.1.0 (engine stays 0.2.0); `sunset-gal run` launches `run.exe`; `-v` short option.
- ✅ `SunsetGal-code_example/` — end-to-end demo project, **kept outside this repo** (sibling `../SunsetGal-code_example`): sg_project.json + script + ui + assets, self-contained runtime (SunsetGal.exe + python310.dll + run.py), README bilingual.
- ✅ Build: zero errors, zero warnings (MSVC 14.51.36231 / Ninja).

### Phase 2 rendering bugs — fixed (2026-08-27)

- ✅ `push_quad` wrote 4 vertices under `TRIANGLELIST` topology → only the top-left
  triangle of each quad rendered (large black region, missing UI). Now emits 6 vertices.
- ✅ Font glyphs had zero-sized alpha bounds: `DWRITE_RENDERING_MODE_OUTLINE` is rejected
  by the 10.0.26100 DWrite; real `glyphAdvances` were missing. Now `NATURAL` + `ALIASED_1x1`
  with correct advances → grayscale AA glyphs.
- ✅ PNG screenshots looked R/B-swapped: WIC `WritePixels` is bidirectional and forced
  `GUID_WICPixelFormat32bppBGRA`; raw backbuffer probe proved the GPU path was correct.
  Fixed the writer to match the negotiated format.

### Phase 3 — Python scripting (2026-08-27)

- ✅ `script::ScriptHost` (`engine/src/script/script_host.cpp`) — embedded CPython 3.10.
  - Hand-written C API exposing the `sg` module: `log / background / show / say / menu / end`.
  - `sg.say` / `sg.menu` return interaction objects; the engine drives the script's
    generator `main()` with `.send(None)`; `advance(choice)` resumes.
  - Module injected into the script globals directly (import machinery workaround).
  - Runtime integration: keyboard advance (Space/Enter), menu navigation (Up/Down/Enter).
  - `ExitProcess(0)` after clean shutdown — embedded python310.dll wedges CRT teardown.

### Phase 4 — Audio & packaging (2026-08-27)

- ✅ `audio::AudioEngine` (`engine/src/audio/audio_engine.cpp`) — XAudio2.
  - RIFF/WAVE decoder (PCM 8/16-bit, IEEE float, WAVE_FORMAT_EXTENSIBLE unwrap).
  - `load` (file) / `load_mem` (buffer, for .vpk) / `play(loop)` / `stop` / `set_volume`.
  - XAudio2 voice interfaces do not derive from IUnknown → raw pointers + `DestroyVoice`.
- ✅ `resource::ResourceArchive` + `vpk_write` (`engine/src/resource/vpk.cpp`) — "SGVK" v1.
  - Header + directory (name/offset/size/CRC32) + XOR-encrypted data (position-keyed).
  - Loose-fs fallback via `set_root`; `read()` lazily seeks and decrypts.
  - CLI `sunset-gal build <project>` packages assets/ + script/ + ui/ → `assets.vpk`.
  - Runtime auto-detects `assets.vpk` (fallback loose files; `--loose` forces loose).
- ✅ BGM: `scripts/gen_demo_assets.py` synthesizes a looping WAV; runtime plays it from
  the archive at 60% volume.

### Phase 5 — Tooling, tests & robustness (2026-08-27 → 2026-08-28, complete)

- ✅ Catch2 unit-test suite (`tests/cpp/`, FetchContent Catch2 v3.7.1, `enable_testing` +
  ctest). Headless (no GPU/audio): **73 test cases / 717 assertions** — vpk write/read
  round-trip (incl. empty payload), corrupt-header rejection, loose-file mode,
  UI hit-testing geometry shared with the runtime via `runtime/src/ui_geometry.h`,
  **script replay save/load** via `tests/cpp/test_script_replay.cpp`, save/load
  management (`[mgmt]`), transition crossfade (`[xfade]`), and the layered
  character-slot state machine. (Note: a handful of `TEST_CASE`s are tagged
  `[.]` and hidden from the default run; `717/73` is the default `sg_tests.exe` count.)
  - Note: `Catch2WithMain` compiles its `main()` as `wmain` under UNICODE, so the
    suite provides its own `main()` in `test_main.cpp`; `/utf-8` on test sources
    avoids C4819 on the GBK console.
  - Running `sg_tests.exe` requires `python310.dll` next to it + `PYTHONHOME` pointing
    to the embedded Python dir (the replay test calls `script.init()`). Build **Release**;
    Debug links the missing `python310_d.lib`.
- ✅ Mouse input: `Window::on_click/pop_click` (`WM_LBUTTONDOWN` client-coord queue,
  mirroring the key queue). Runtime: clicking a menu option selects it, clicking
  the dialogue box advances — hit geometry lives in `ui_geometry.h` and is unit-tested.
- ✅ Hover cursor: main-page buttons switch the Win32 cursor on mouse-over.
- ✅ Crash dumps: `runtime/src/crash_handler.{h,cpp}` — `SetUnhandledExceptionFilter`
  + `MiniDumpWriteDump` (dbghelp) writes `run_crash.dmp` and logs the fault address.
  Verified via `run.exe --crash-test` (0xC0000005 → 56 KB minidump).
- ✅ Build robustness: `scripts/sg_build_driver.py` UTF-16-safe driver, `build.ps1` passes
  `FETCHCONTENT_UPDATES_DISCONNECTED=ON` (no FetchContent git-update hangs).
- ✅ End-to-end verified: vpk mode loads textures + BGM + script, main-page screenshot PASS
  (`preview_continue.png`, 5-button title screen), and self-contained Python bundle boot
  PASS (`preview_selfcontained.png`, logs `[Python] using Python bundle at ...`).

### Main Page UI (2026-08-28)

- ✅ Configurable title screen driven by `ui/main_page.json`.
  - `background`, `bg_color`, `title` / `title_image`, `buttons[]`.
  - Each button: `label`, `action` (`start`/`quit`/`settings`/`load`/`continue`),
    `align` (`left`/`center`/`right`), optional `image`/`image_selected`/`nine_slice`.
  - Buttons can be text-only, image-only, or image + text; default is clean text menu
    (selected = gold + underline, others = dim white, dark translucent band, hint line).
- ✅ Hit geometry lives in `runtime/src/ui_geometry.h` (`MainPageButtonGeo`,
  `main_page_button_at()`), shared with unit tests.
- ✅ Rendered by `runtime/src/main.cpp` (`MainPage`, `MainPageButton`, `parse_main_page()`,
  `draw_main_page()`); mode-branched input/tick/draw via `RunMode` (`MainPage`/`Story`/`Settings`/`LoadSlots`).
- ✅ Actions wired:
  - `start` → begin new game (`script.reload()` → Story).
  - `continue` → load newest save slot.
  - `settings` → open settings overlay.
  - `load` → open load-slots overlay.
  - `quit` → exit.

### Save/Load + Settings (2026-08-28)

- ✅ Replay-based checkpoint system (avoids pickling a live Python generator coroutine).
  - `ScriptHost::step_index()` counts each pausing interaction (`say`/`menu`/`wait`/`fade_*`/`shake`/`transition`).
  - `ScriptHost::record_choice(choice)` appends a menu choice to `choice_path_`.
  - `ScriptHost::replay_to(target_step, choices)` reloads the script and fast-forwards
    to `target_step`, feeding recorded choices at menus strictly *before* the target.
    A save taken while sitting on a menu stops on that menu without polluting `choice_path_`.
- ✅ Runtime persistence in `runtime/src/main.cpp`:
  - `save/settings.json` — `master_volume`, `text_speed`, `font_scale`.
  - `save/slot_N.json` — `script`, `step`, `choices`, `scene` snapshot (`bg`/`ch`/`speaker`/`line`), timestamp.
  - F5 quick-save writes to slot 1.
- ✅ Settings overlay: ↑/↓ select, ←/→ adjust, Esc/Enter save & return.
- ✅ Load-slots overlay: ↑/↓ select, Enter load, Esc back.

### Multi-character layered scenes (Phase 6, 2026-08-29)

- ✅ Named character slots replace the single-sprite model. `ScriptHostImpl`
  keeps `std::map<std::string, CharSprite> chars_` keyed by slot name; `sg.show`
  is now a thin wrapper that writes slot `"main"` (legacy scripts unaffected).
- ✅ Slot API (all immediate, no `yield`): `sg.char(name, path, x, y, h, scale, z)`
  upserts a slot; `sg.hide(name)` erases it; `sg.clear_characters()` clears all;
  `sg.move_character(name, **kwargs)` patches x/y/h/scale/z; `sg.set_expression(name, path)`
  swaps the sprite; `sg.set_tint(name, r, g, b, a)` sets the tint; `sg.anim(name, frames, fps, loop)`
  starts frame animation; `sg.stop_anim(name)` stops it.
- ✅ `CharSprite` carries `path / x / y / h / scale / tint_* / z / frames / anim_fps /
  anim_loop / anim_t / anim_idx / anim_active`. `ScriptHost::tick(dt)` advances
  `anim_t` for active slots and rewrites `path` to the current frame — so
  animation **freezes on pause** (no `tick` while paused) and replays
  deterministically.
- ✅ `characters()` returns visible, non-empty slots **sorted by `z` ascending**
  (back-to-front). The runtime (`runtime/src/main.cpp`) draws each through a
  per-slot texture cache `char_tex_` / `last_char_path_` and applies the slot tint
  via `draw_texture(tex, x, y, w, h, Color::rgba(...))`. `s.last_ch` is taken from
  the lowest-`z` visible slot for save/load + HUD compatibility.
- ✅ `reset_script_state()` clears `chars_` so a fresh script start has no stale slots.

### Self-contained Python distribution (Phase 11)

- `scripts/bundle_python.py` copies `python310.dll` + a curated `Lib/` from the developer's
  Python 3.10 install into `runtime/python/` (~21 MB).
- `runtime/src/main.cpp` boot loader searches for `python310.dll` and sets `PYTHONHOME`
  *before* `Py_Initialize()`:
  1. `<exedir>/python/` — shipped bundle (no host Python needed).
  2. `<exedir>/` — loose dll next to the executable.
  3. `SG_PYTHON_DLL_DIR` — build-time fallback for the development machine.
- Build-time detection stays 3.10+: `find_package(Python3 COMPONENTS Development)` has no
  upper version cap. Runtime is pinned to the shipped 3.10 interpreter for embedded ABI stability.
- Verified by `--shot`: engine logs `[Python] using Python bundle at ...` and Python 3.10.11
  initializes successfully from the shipped bundle.

### Deferred

- ✅ SDF font baking (grayscale alpha atlas, Phase 2).
- ✅ OGG/MP3/FLAC decode via Media Foundation (Phase C); OGG needs the Windows
  "Web Media Extensions" feature on the host.
- ✅ DPI adaptive UI (Phase D): window opens at device-pixel size for the
  monitor's DPI and handles `WM_DPICHANGED`; `ui_scale` (= backbuffer height /
  720) keeps text/UI a constant physical size. At 96 DPI behavior is unchanged.
- ✅ Script flow control (`label`/`jump`), `choice` alias (Phase B).
- ✅ Installer / packaging: `scripts/package_demo.py` (self-contained zip) and
  `packaging/SunsetGal-installer.nsi` (NSIS). Code signing still deferred.
- ✅ Author-config freedom (Phase G): `sg_project.json` `window` / `keys` /
  `auto_advance` / `font_size`; input routed through a `KeyBindings` table
  (`runtime/src/ui_keys.h`) — no hardcoded `VK_*` in mode handlers.
  Precedence: CLI flag > config > code default.
