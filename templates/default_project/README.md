# my_novel

A scaffolded SunsetGal project — a Windows-native 2D visual novel powered by
DirectX 12 + embedded Python.

一个由 SunsetGal 引擎脚手架生成的视觉小说项目（DirectX 12 渲染 + 嵌入式 Python 驱动）。

## Quick start / 快速启动

```powershell
# Launch immediately (double-click works too) / 直接启动（也可双击）
python run.py
# or / 或
.\SunsetGal.exe

# With the packaged asset archive / 打包后运行
sunset-gal package .
python run.py            # run.py auto-mounts assets.rpa / assets.vpk

# Verification screenshot / 无交互截图验证
python run.py --shot shot.png --frames 75 --novsync
```

- `run.py` locates the engine runtime: it prefers the bundled `SunsetGal.exe`
  next to it, then the standard dev-tree locations. Override with the
  `SUNSET_GAL_RUNTIME` environment variable.
- `SunsetGal.exe` is a copy of the engine runtime bundled by `sunset-gal make`;
  it treats its working directory as the project root, so double-clicking it
  inside the project folder just works.
- Extra arguments after `run.py` are forwarded to the engine.

- `run.py` 负责定位引擎：优先使用旁边的 `SunsetGal.exe`，其次常见开发路径，
  也可用环境变量 `SUNSET_GAL_RUNTIME` 覆盖。
- `SunsetGal.exe` 由 `sunset-gal make` 捆绑（引擎运行时的副本），它以工作目录
  作为项目根，因此在项目目录内双击即可直接运行。
- `run.py` 后面的参数会原样透传给引擎。

## Layout / 目录结构

```
my_novel/
├── run.py                # launcher / 启动器（python run.py）
├── SunsetGal.exe         # bundled runtime (created by `make`) / 引擎运行时
├── script/
│   └── main.py          # narrative entry (Python) / 剧情入口
├── ui/
│   ├── dialogue.json    # dialog box styling / 对话框样式
│   └── main_page.json   # title-screen config (optional) / 主页面配置（可选）
├── assets/
│   ├── bg/              # backgrounds / 背景
│   ├── character/       # character sprites / 立绘
│   ├── ui/              # 9-slice panels etc. / 九宫格面板等
│   └── audio/
│       ├── bgm/         # background music / 背景音乐
│       ├── voice/       # voice lines / 语音
│       └── se/          # sound effects / 音效
└── sg_project.json      # project manifest / 项目清单
```

## Build & Run (CLI) / 命令行构建与运行

```powershell
sunset-gal package .    # compile script/ -> game.pyd, pack assets/ -> assets.rpa
sunset-gal run   .      # launch the project
```

## Customization / 定制

- Edit `script/main.py` to write the story / 编辑 `script/main.py` 编写剧情。
  This is **real Python** driven by the injected `sg` module — see
  `docs/AUTHORING.md` for the full authoring syntax and API reference.
  `sg.pyi` at the project root gives your editor autocomplete for `sg.*`.
  / 这就是由注入的 `sg` 模块驱动的**真正的 Python**，完整作者语法与 API 参考见
  `docs/AUTHORING.md`。项目根目录的 `sg.pyi` 为你的编辑器提供 `sg.*` 自动补全。
- Edit `ui/dialogue.json` to restyle the dialog box and text / 编辑 `ui/dialogue.json` 调整对话框与文本样式。
- `ui/main_page.json` (optional) defines a configurable title screen: a user
  background, a text **or** PNG title, and left/center/right text buttons
  (default center). When present with ≥1 button, the app starts on the title
  screen instead of jumping straight into the story. See `docs/MAINPAGE_SCHEMA.md`
  for the full field reference. / `ui/main_page.json`（可选）定义可配置主页面：
  自定义背景、文字**或**PNG 标题、左/中/右文字按钮（默认居中）。存在且 ≥1 按钮时，
  应用先进入主页面而非直接进入剧情。字段说明见 `docs/MAINPAGE_SCHEMA.md`。
- Drop assets into `assets/`; the runtime reads them loose or from `assets.vpk` / 将素材放入 `assets/`，运行时 loose 或 vpk 均可读取。

