# SunsetGal 技术栈与打包策略（Tech Stack & Packaging Policy）

> 本文档是 SunsetGal 项目**技术栈选型**与**分发策略约束**的权威说明。
> 与 `docs/ARCHITECTURE.md`（模块 / 线程 / 构建状态）互补：本文档聚焦“用什么技术”与
> “项目创建/打包阶段允许与不允做什么”。三条硬约束（第 2 节）即本项目的设定基线。

## English Abstract

SunsetGal is a Windows visual-novel runtime: a C++23 / DirectX 12 engine that embeds CPython 3.10,
packaged through a C++ CLI (`sunset-gal`) plus lightweight Python distribution scripts. Three hard
packaging constraints define the project baseline:
1. No **author** Python is executed during project *create* / *package* — only lightweight framework
   Python tooling is allowed.
2. Authors edit multi-file code where the only executable format is `.py`; at package time those files
   are compiled into a loadable `.pyd` / `.dll`.
3. Art assets are packaged with `.rpa` (XOR-obfuscated SGRP archive).

This document is the canonical statement of that policy.

---

## 1. 技术栈总览

| 层 | 选型 | 说明 |
| --- | --- | --- |
| 引擎 | C++23，MSVC v143 | 静态库 `sg_engine`；pImpl 子系统 |
| 渲染 | DirectX 12 + Win32 | `render::Renderer`（FLIP_DISCARD）；WIC 解码 PNG/JPEG/BMP/TIFF |
| 文本 | DirectWrite | 灰度 alpha 图集（SDF 延后），`kSs=4` |
| 音频 | XAudio2 + Media Foundation | WAV/MP3/FLAC 原生；OGG 需宿主“Web Media Extensions” |
| 脚本 | 内嵌 CPython 3.10 | `sg` 模块；生成器协程；replay 存档/读档 |
| 资源 | SGVK v1 / SGRP | 加密归档；`assets.vpk`（旧）/ `assets.rpa`（新） |
| 运行时 | `run.exe` | 启动引擎 + 脚本循环（`--shot`/`-loose` 等开关） |
| 工具链 | CMake ≥ 3.25，Ninja | fmt 1.10 / spdlog 1.13 经 FetchContent |
| 分发 CLI | C++ `sunset-gal.exe` | `make` / `package` / `run` / `info` / `list` / `clean` / `version` / `help`（`build` 已弃用→`package`） |
| 打包 | 轻量 Python `package_demo.py` | 仅编译 + 归档，不执行项目代码 |

---

## 2. 三条硬性约束（设定为项目基线）

### 约束一 — 项目创建 / 打包阶段不执行项目 Python；允许“轻量 Python”

- **含义**：当用户执行 `sunset-gal make <项目>` 创建脚手架，或 `python scripts/package_demo.py`
  打包分发时，**绝不 `import` / 运行作者编写的 `.py`**。项目本身不需要在构建期被 Python 解释器执行。
- **允许**：引擎自己的构建驱动 `scripts/sg_build_driver.py`、分发打包脚本 `scripts/package_demo.py`、
  以及运行时随附的内嵌解释器包（`python310.dll` + `runtime/python/Lib/`）——这些“轻量 Python”是
  **框架工具**，不是项目代码。
- **边界**：运行时（`run.exe` 启动后）由内嵌 CPython 执行游戏脚本属于**运行期**，不受此约束限制。
  约束只针对“创建 / 打包”这两个工程动作。

### 约束二 — 可编辑多文件代码；可执行代码仅限 `.py`；打包为 `.pyd` / `.dll`

- **含义**：作者可多文件创作（`script/main.py`、`ui/main_page.py`、任意 `my_module.py`），通过 `sg`
  API 互相 `import`；**所有可执行逻辑必须落在 `.py` 文件**。配置 / 数据（`.json`、`.ttf`、`.png`、音频）
  不是可执行代码，不在此列。
- **打包**：打包器按确定顺序（`sorted(rglob("*.py"))`）依次收集作者 `.py`，编译为字节码并打包进
  **单一可加载的 `game.pyd`**（zipimport 容器；目录布局镜像源码：`script/main.pyc`、`ui/main_page.pyc`、
  `my_module.pyc`，并为每个包目录补 `__init__.pyc`）。引擎在启动时把 `game.pyd` 加入 `sys.path` 后
  `import script` / `import ui.main_page`。明文 `.py` 仅作为开发期 `--loose` 回退。
  - **关于"动态链接库"**：默认实现是 *zipimport 字节码容器* `game.pyd`（CPython 可加载、非明文），已满足
    "打包为可加载库、不随分发泄露明文"的意图；策略同时提供经 **Cython** 编译为真正 `.pyd` 扩展模块的强化方案
    —— `sunset-gal package <项目> --method cython` 会把每个作者 `.py` 编译为 `game/script/main.pyd`、
    `game/ui/main_page.pyd` 等**真实原生扩展模块**（见第 6 节与映射表）。Nuitka 亦可作为替代编译器。
    两种模式都不改动三条约束的语义。
- **边界**：引擎 / 工具链自身（C++ 与轻量 Python）不在“可执行代码仅限 `.py`”之列；该约束只约束
  **作者项目内容**。

### 约束三 — 美术资源用 rpa 打包

- **含义**：作者美术（`assets/**`：png / jpg / ttf / 音频等）打包进单一 `assets.rpa`
  （SunsetGal “SGRP” 格式：XOR 混淆 + CRC32，与 `vpk` 同源，仅 magic 不同 `SGRP`）。
- **当前实现**：`sunset-gal package <项目>` 调 `package_project.py::pack_rpa()` 将 `assets/` 整树写入
  `assets.rpa`，虚拟路径保持 `assets/...`，引擎经同一 `ResourceArchive` 读取器加载
  （`vpk.cpp::open()` 同时接受 `SGVK` 与 `SGRP` magic）。分发产物中删除松散 `assets/`。
- **边界**：松散 `assets/` 仅用于开发期；分发产物必须是 `assets.rpa`（旧 `assets.vpk` 作为向后兼容
  回退，运行时优先 `assets.rpa`）。
  - **规范命令**：`sunset-gal package <项目>` 在产出 `game.pyd` 的同时打包 `assets.rpa`；旧
    `sunset-gal build`（仅打 `assets.vpk`）已弃用，转发到 `package` 并打印警告。

---

## 3. 当前实现映射（文件级）

| 约束 | 负责文件 / 符号 | 关键行为 |
| --- | --- | --- |
| 一 | `cli/src/commands.cpp`（`make`） | 仅写模板文件，**不执行**项目 Python |
| 一 | `cli/src/commands.cpp`（`package`） | 调轻量 Python 打包器 `package_project.py`，**不执行**项目代码 |
| 一 | `scripts/package_project.py` | 仅 `compile()` + `zipfile`，**不执行**项目 Python |
| 二 | `sunset-gal package <项目>` → `package_project.py::compile_user_code` | 收集 `.py` → 编译 → 写入 `game.pyd` 容器（默认） |
| 二 | `sunset-gal package <项目> --method cython` → `compile_user_code_cython` | 收集 `.py` → Cython + MSVC 编译 → `game/` 下真实 `.pyd` 扩展模块（可选强化） |
| 二 | `engine/src/script/script_host.cpp::load_from_package` | 把 `game.pyd` / `game/` 目录加入 `sys.path`，加载 `script` / `ui` |
| 二 | `runtime/src/main.cpp`（1762–1779） | 存在 `game.pyd` **或** `game/` 目录则进入 “compiled package” 模式 |
| 三 | `sunset-gal package <项目>` → `package_project.py::pack_rpa` | `assets/` → `assets.rpa`（SGRP） |
| 三 | `engine/src/resource/vpk.cpp`（`kMagicRpa = "SGRP"`） | 读取 SGRP 归档 |
| 三 | `runtime/src/main.cpp`（1779–1788） | 优先 `assets.rpa`，回退 `assets.vpk` |

---

## 4. 轻量 Python 的边界（明确清单）

- ✅ **引擎构建**：`scripts/sg_build_driver.py` —— 在宿主把 `run.exe` / `sunset-gal.exe` 构建并部署到
  `bin/` 与 `..\SunsetGal-code_example`。属**引擎工程**，不是项目打包。
- ✅ **项目打包**：`scripts/package_project.py`（由 `sunset-gal package` 调用）—— 仅“编译 + 归档”，不运行作者代码；`package_demo.py` 是其 demo 分发封装。
- ✅ **运行时内嵌解释器**：`python310.dll` + `runtime/python/Lib/`（约 23 MB，随 `run.exe` 部署）。
- ❌ **在 `make` / `package` 阶段** `import` 或执行作者的 `script/main.py`、`ui/main_page.py` 等。

---

## 5. 项目目录与打包产物对照

开发期项目（`templates/default_project/` 或 `SunsetGal-code_example/`）：

```
sg_project.json
script/main.py
ui/main_page.py      ui/main_page.json      ui/dialogue.json
assets/...           README.md              sg.pyi
```

打包后分发（`game.pyd` + `assets.rpa`；明文 `.py` 与松散 `assets/` 已移除）：

```
run.exe
python310.dll
python/                 # 内嵌解释器 Lib 包
game.pyd                # 作者代码（编译字节码容器）
assets.rpa              # 美术资源（SGRP）
sg_project.json
ui/                     # 仅 JSON 配置（dialogue.json / main_page.json）
README.md
```

---

## 6. 设计理由与未决项

**理由**
- 创建/打包不执行项目 Python → 工程动作可重现、无副作用、不依赖作者代码可运行性。
- `.py` 单格式 + 编译为库 → 统一可执行入口，明文不随分发，降低被阅读/篡改的门槛。
- rpa 美术打包 → 单文件分发、XOR 混淆、与引擎资源读取器原生兼容（复用 VibeDoMuse `RpaArchive` 思路）。

**已实现的可选强化方案 —— `--method cython`（真 .pyd 扩展模块）**
- 约束二默认采用 *zipimport 字节码容器* `game.pyd`（非明文、可加载，已满足意图）。可选的更强混淆方案已实现：
  `sunset-gal package <项目> --method cython` 经 **Cython 0.29 + 宿主 MSVC** 把每个作者 `.py` 编译为真正的
  `.pyd` 扩展模块，按源码树布局落盘为 `game/` 目录（`game/script/main.pyd`、`game/ui/main_page.pyd` …），
  并为包目录补 `__init__.py`。运行时把 `game/` 加入 `sys.path` 后 `import script.main`（与 `game.pyd` 同路径
  语义）。Nuitka 可作为替代编译器接入同一 `game/` 布局。两种模式都不改动三条约束的语义；
  `game.pyd` 仍是零依赖的默认，旧构建/示例不受影响。
