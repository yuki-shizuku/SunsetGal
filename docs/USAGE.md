# SunsetGal 使用文档 / Usage Guide

> 本文件是 **使用文档（实操向）**，讲解如何构建、运行、编写剧本、打包与排错。
> 项目概览与架构说明见仓库根目录的 `README.md`。
> This is the **practical usage guide** (build / run / author / package / troubleshoot).
> For the project overview and architecture, see `README.md` at the repo root.

---

## 目录 / Contents

1. [环境要求 / Prerequisites](#1-环境要求--prerequisites)
2. [获取源码 / Getting the source](#2-获取源码--getting-the-source)
3. [构建引擎 / Building the engine](#3-构建引擎--building-the-engine)
4. [运行演示 / Running the demo](#4-运行演示--running-the-demo)
5. [编写你的视觉小说 / Authoring your visual novel](#5-编写你的视觉小说--authoring-your-visual-novel)
6. [打包与分发 / Packaging & distribution](#6-打包与分发--packaging--distribution)
7. [CLI 参考 / CLI reference](#7-cli-参考--cli-reference)
8. [无头验证 / Headless verification](#8-无头验证--headless-verification)
9. [排错 / Troubleshooting](#9-排错--troubleshooting)
10. [仓库布局与跟踪范围 / What is tracked](#10-仓库布局与跟踪范围--what-is-tracked)

---

## 1. 环境要求 / Prerequisites

| 需求 / Requirement | 说明 / Notes |
| --- | --- |
| **Windows 10 / 11** | 引擎链接 DX12 / DirectWrite / XAudio2，均为微软专属 API。**MinGW / GCC 无法构建**。 |
| **MSVC v143 工具集** | 随 Visual Studio 2022（Build Tools 或 Community）安装，选「使用 C++ 的桌面开发」工作负载。 |
| **Windows 10 / 11 SDK** | 提供 DX12 / DirectWrite / XAudio2 头文件与导入库（建议 10.0.26100+）。 |
| **Python 3.10** | 仅用于运行构建驱动与脚本层；运行时由自包含 `python/` 包提供，玩家无需安装 Python。 |
| **CMake ≥ 3.25 + Ninja**（可选） | 构建驱动自动定位；Ninja 可加速（`winget install Ninja-build.Ninja`）。 |
| **vcpkg**（可选） | 仅加速 `fmt` + `spdlog` 获取；缺省时 `engine/CMakeLists.txt` 回退到 FetchContent。 |

构建驱动 `scripts/sg_build_driver.py` 会通过 `vswhere` 自动激活 `vcvars64.bat`，
**无需**手动打开「Developer Command Prompt」。

---

## 2. 获取源码 / Getting the source

```powershell
# 从仓库根目录（本仓库已是本地 git 仓库）
git status

# 如需拉取远端（由你本人执行 push / pull，AI 不自动推送）
git remote add origin <your-repo-url>   # 仅首次
git pull --rebase origin main
```

> 仓库只跟踪**源码、文档、构建脚本、配置**。所有编译产物（`bin/`、`build/`、`dist/`）、
> 自包含 Python 包（`runtime/python/`）、打包产物（`*.rpa`、`game.pyd`）与本地元数据
> （`.workbuddy/`、`.trae/`）均在 `.gitignore` 中排除。详见第 10 节。

---

## 3. 构建引擎 / Building the engine

唯一的、自包含的构建入口是 **`scripts/sg_build_driver.py`**。它自行配置 MSVC /
Windows SDK / Python 环境，构建到纯 ASCII 目录 **`D:\SGbuild`**（CJK 路径会破坏
CMake 的 FetchContent 步骤），并把 `run.exe` + `python310.dll` + `sunset-gal.exe`
部署到 `<repo>\bin` 与 `..\SunsetGal-code_example`（双击运行的演示目录）。

```powershell
# 在仓库根目录，任意 Windows 终端：
python scripts/sg_build_driver.py run            # 构建 run.exe + 部署（增量，快）
python scripts/sg_build_driver.py run clean      # 清空 D:\SGbuild 并从头重建
python scripts/sg_build_driver.py sunset-gal     # 构建 sunset-gal CLI 工具
python scripts/sg_build_driver.py tests          # 构建并运行 Catch2 测试套件
python scripts/sg_build_driver.py verify-ui      # 无头 UI 回归（见第 8 节）
```

说明：
- `run` / `sunset-gal` 均为 **Release** 构建，链接仓库自带的 `python310.lib`。
  Debug 构建需要缺失的 `python310_d.lib`，故不支持。
- `tests` 会开启 `SG_BUILD_TESTS=ON`，首次配置会下载 Catch2（较慢），之后为增量。
- 构建产物**不进仓库**：`D:\SGbuild` 在仓库外；`bin/` 被 `.gitignore` 忽略。

### 自包含 Python 包（可选） / Self-contained Python bundle

若要重新生成 `runtime/python/`（被 `.gitignore` 忽略，可随时再生）：

```powershell
python scripts/bundle_python.py        # -> runtime/python/ (~24 MB)
```

运行时引导程序按 `<exedir>/python/` → `<exedir>/` → `SG_PYTHON_DLL_DIR` 顺序查找
`python310.dll`，并把 `PYTHONHOME` 指向自包含包，**玩家无需安装 Python**。

---

## 4. 运行演示 / Running the demo

演示项目位于仓库**父级** `..\SunsetGal-code_example`（不在本仓库内）。

```powershell
# 双击演示目录里的 run.exe，或从仓库根目录启动：
.\bin\run.exe ..\SunsetGal-code_example
scripts\run.cmd ..\SunsetGal-code_example          # 等价封装

# 无头截图（不保留窗口）——适合验证：
.\bin\run.exe ..\SunsetGal-code_example --loose --shot out.png --frames 5
```

`run.exe` 接受一个可选的 `project_dir` 参数；省略时依次使用当前目录、自身所在目录
（因此双击 `SunsetGal-code_example\run.exe` 即可直接运行）。

---

## 5. 编写你的视觉小说 / Authoring your visual novel

剧本就是**真正的 Python 文件**。引擎内嵌 CPython 3.10，注入原生 `sg` 模块；
用生成器 `main()` 编写，`yield sg.<交互指令>(...)` 会暂停剧本等待玩家推进。

```powershell
# 1) 先构建 CLI
python scripts/sg_build_driver.py sunset-gal

# 2) 用模板脚手架一个新项目
.\bin\sunset-gal.exe make my_novel

# 3) 编辑 my_novel/script/main.py（真实 Python，见下），以及
#    my_novel/ui/dialogue.json、my_novel/ui/main_page.json

# 4) 运行
.\bin\run.exe my_novel
```

最小剧本示例（`my_novel/script/main.py`）：

```python
def main():
    sg.background("assets/bg/room.jpg")
    sg.show("assets/character/hero.png", x=0.06, h=0.72)
    yield sg.say("旁白", "欢迎来到你的视觉小说。")
    choice = yield sg.menu("接下来？", ["图书馆", "天台"])
    if choice == 0:
        yield sg.say("旁白", "图书馆很安静。")
    sg.end()
```

编辑器自动补全：每个 `make` 出的项目都带 `sg.pyi` 类型存根，提供 `sg` API 提示。
完整 API 见 `docs/AUTHORING.md` 与 `templates/default_project/sg.pyi`。

### 常用 `sg` API（速查）/ Common `sg` API (cheat sheet)

| 类别 / Kind | API |
| --- | --- |
| 场景 / Scene | `sg.background(path)` · `sg.show(path, x=, h=)` · `sg.hide()` |
| 对话 / Dialogue | `sg.say(who, text)` · `sg.menu(prompt, choices)` → 返回所选下标 |
| 控制流 / Flow | `sg.label(name)` · `sg.jump(name)` · `sg.call(name)` · `sg.ret()` |
| 音频 / Audio | `sg.play_bgm(path, volume=, loop=)` · `sg.stop_bgm()` · `sg.play_sfx(path)` · `sg.voice(path)` |
| 特效 / FX | `sg.wait(sec)` · `sg.fade_out(duration=, r=, g=, b=)` · `sg.fade_in(duration=)` · `sg.shake(duration=, intensity=)` · `sg.transition("crossfade", dur, "new.png")` |
| 变量 / Vars | `sg.set_var(name, value)` · `sg.get_var(name)` · `sg.menu(..., var=name)` |
| 设置 / Config | `sg.set_text_speed(cps)` · `sg.set_auto_advance(ms)` · `sg.set_font(path, size=)` · `sg.set_window_title(t)` |
| 其它 / Misc | `sg.log(msg)` · `sg.screenshot(path)` · `sg.end()` |

> 存档采用 **replay-based**（记录 step + 选项路径后确定性重放），不 pickle 活生成器，
> 因此存档/读档/快进都能确定性重建状态。

---

## 6. 打包与分发 / Packaging & distribution

### 打包你的项目 / Package your project

```powershell
.\bin\sunset-gal.exe package my_novel            # 默认：脚本 -> game.pyd，美术 -> assets.rpa
.\bin\sunset-gal.exe package my_novel --method cython   # 可选 cython 编译
```

打包策略（硬约束）：**create / package 阶段绝不执行项目 Python**；脚本编译为
`game.pyd`（zipimport 容器），美术打包为 `assets.rpa`（SGRP，XOR+CRC）。
运行时按 `assets.rpa → assets.vpk → 松散文件` 的优先级加载。

### 打包演示为可分发包 / Package the demo as a distributable

```powershell
python scripts/package_demo.py     # -> dist/SunsetGal-<name>-<version>.zip（自包含，解压即点 run.exe）
                                   #    同时生成 dist/stage/ 作为 NSIS 安装包源
```

NSIS 安装包（需本机安装 NSIS 后用 `makensis` 编译）：

```powershell
makensis packaging/SunsetGal-installer.nsi
```

### 本地 build/ 目录 / Local `build/` directory

本仓库约定将**最终打包产物**放在仓库内的 `build/` 目录（已被 `.gitignore` 忽略，
不提交）。你可以把 `bin/` 里的 `run.exe` + `sunset-gal.exe` + `python/` 包，或
`dist/` 里的分发 zip，复制到 `build/` 留存。例如：

```powershell
# 将引擎运行时分发件汇集到 build/
xcopy /E /I bin\* build\
```

---

## 7. CLI 参考 / CLI reference

`sunset-gal.exe` 子命令：

| 子命令 / Subcommand | 作用 / Action |
| --- | --- |
| `make <dir>` | 从模板脚手架新项目 |
| `package <dir> [zip\|cython]` | 打包（脚本→game.pyd，美术→assets.rpa） |
| `run [project_dir] [flags]` | 启动 `run.exe`（透传调试参数） |
| `info` | 查看引擎/CLI 版本与当前环境 |
| `list` | 列出项目/模板 |
| `check <dir>` | 静态校验（manifest schema、`ast.parse`、资源引用扫描） |
| `clean` | 仅删除 `game.pyd`、`game/`、`assets.rpa`、`assets.vpk` |
| `version` / `help` | 版本 / 帮助 |

> `build` 已废弃，转发到 `package` 并给出弃用提示。

`run.exe` 调试 / 无头参数（部分）：

| 参数 / Flag | 效果 / Effect |
| --- | --- |
| `--debug` | 实时 HUD（FPS / 模式 / 当前步 / 说话人 / 背景 / 变量 / 音频 / 跳过）；F3 切换 |
| `--log-level <L>` / `-v` | 日志级别（`trace\|debug\|info\|warn\|error`） |
| `--no-audio` | 静音（调试无音频设备时） |
| `--trace` | 每步脚本日志 |
| `--start-mode save\|load` | 启动即打开存档/读档选择器 |
| `--auto-quick-save` | 首帧自动快存到槽 1（生成 `save/slot_1.png` 缩略图） |
| `--pause` | 启动即进入暂停浮层 |
| `--crossfade` | 无头播放 `assets/bg/BG.jpg → assets/ui/title.png` 交叉淡入 |
| `--shot <png> --frames N` | 无头截图 N 帧后退出 |

---

## 8. 无头验证 / Headless verification

一条命令对**已部署的 demo** 断言真实产物（缩略图管线、槽位网格、暂停界面、交叉淡入、
资源包健康），无需 GUI 注入：

```powershell
python scripts/sg_build_driver.py verify-ui     # = python scripts/sg_verify_ui.py
```

场景：

- `a_story` — `--auto-quick-save --shot`：断言 `save/slot_1.png`（480×270）与写入日志、故事截图尺寸/宽高比。
- `b_save_grid` / `c_load_grid` — `--start-mode save|load --shot`：槽位网格截图渲染。
- `d_pause` — `--pause --shot`：暂停界面渲染（hover-vs-keyboard 修复的回归护栏）。
- `e_crossfade` — `--crossfade`：混合帧与预混合帧字节差 > 1024，证明确实叠加第二张图。

运行前后自动快照并还原 demo 的 `save/` 目录；失败场景自动重试一次；退出码 0 = 全部硬断言通过。

---

## 9. 排错 / Troubleshooting

| 现象 / Symptom | 处理 / Fix |
| --- | --- |
| `cl.exe` 找不到 / LNK 错 | 确认已装 MSVC v143 + Win SDK；构建驱动应自动 `vcvars64`。不要用 MinGW/GCC。 |
| FetchContent 卡住 / 失败 | 构建驱动传 `FETCHCONTENT_UPDATES_DISCONNECTED=ON`；或设 `VCPKG_ROOT` 用 vcpkg。 |
| 构建目录含 CJK 导致失败 | 构建驱动固定用 `D:\SGbuild`（纯 ASCII）。不要在 CJK 路径下放 CMake 构建树。 |
| 运行时报 `No module named 'encodings'` | 自包含 `python/` 包不完整（缺 `Lib/encodings`）。重跑 `scripts/bundle_python.py`。 |
| 截图 R/B 反色 | WIC 写像素格式问题——已修复；如仍出现，检查 `runtime/src/png_writer.h`。 |
| 无头运行窗口残留 | `taskkill /F /IM run.exe` 清理。 |
| 测试线程 COM 报错 | `persist.cpp::encode_png` 已对 `RPC_E_CHANGED_MODE` 回退到 MTA，正常。 |

---

## 10. 仓库布局与跟踪范围 / What is tracked

```
SunsetGal/                          (本仓库跟踪的内容)
├── CMakeLists.txt  vcpkg.json     构建配置
├── .gitignore                     排除规则（见下）
├── .github/workflows/ci.yml       CI（Windows + 构建驱动跑测试）
├── .editorconfig
├── engine/                        C++23 引擎核心（.h / .cpp，无二进制）
├── cli/                           sunset-gal.exe 源码
├── runtime/
│   ├── CMakeLists.txt
│   └── src/                       run.exe 源码 + 头文件式 UI 表
│   (runtime/python/ 被忽略——自包含 Python 包，可再生)
├── scripts/                       sg_build_driver.py 等构建/打包/校验脚本
├── templates/default_project/     项目脚手架（main.py / sg.pyi / sg_project.json / ui/*）
├── tests/cpp/ + tests/assets/     Catch2 测试 + 音频夹具
├── docs/                          ARCHITECTURE / AUTHORING / USAGE / HANDOVER / ...
├── packaging/SunsetGal-installer.nsi
├── README.md                      项目说明文档（概览/架构/构建/运行/编写）
└── build/                         （被忽略）本地打包产物存放目录
```

**被 `.gitignore` 排除、不提交的内容：**

- `build/` `out/` `dist/` `bin/` —— 编译 / 部署 / 分发产物
- `runtime/python/` —— 自包含 Python 3.10 包（`*.dll` + `Lib/`）
- `*.exe` `*.dll` `*.lib` `*.obj` `*.pdb` 等编译器产物
- `*.vpk` `*.rpa` `game.pyd` `game/` —— 资源/脚本打包产物
- `__pycache__/` `*.pyc`
- `.trae/` `.workbuddy/` `*.log` `*.dmp` `preview_*.png` —— 本地工具/日志/转储/截图

> 这些是「非需要的东西」——已通过 `.gitignore` 严格筛查，初始提交只会包含上述
> 被跟踪的源码与文档。
