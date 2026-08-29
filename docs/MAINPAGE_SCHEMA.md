# 主页面配置 Schema / Main-Page Configuration Schema

`ui/main_page.json` 驱动 SunsetGal 的**可配置标题屏（主页面）**。
当该文件存在且 `buttons` 非空时，应用启动时先进入主页面；
否则直接进入剧情（向后兼容）。

`ui/main_page.json` drives SunsetGal's **configurable title screen (main
page)**. When this file exists with a non-empty `buttons` array, the app boots
into the title screen; otherwise it goes straight into the story (backward
compatible).

> **Python 驱动（推荐 / Recommended）**：除 JSON 外，你还可以用真正的 Python
> 写主页面 —— 见下文「[Python 驱动主页面](#python-驱动主页面--python-driven-main-page)」。
> 当 `ui/main_page.py` 存在时，**优先于** `ui/main_page.json`。

> **Python-driven (recommended)**: besides JSON, you can write the main page in
> real Python — see *[Python-driven main page](#python-驱动主页面--python-driven-main-page)*
> below. When `ui/main_page.py` exists it **takes precedence over** `ui/main_page.json`.

---

## 字段总览 / Field overview

| 字段 Field | 类型 Type | 默认 Default | 说明 |
|---|---|---|---|
| `background` | string | — | 背景图路径（相对项目根，经资源归档读取）。缺失则回退程序化渐变。 / Background image path (resource-archive relative). Falls back to a procedural gradient if missing. |
| `bg_color` | string `"r,g,b"` | `"0.02,0.03,0.06"` | 清屏底色，范围 0–1。 / Clear color, 0–1 floats. |
| `title` | string | — | 文字标题（无 `title_image` 时使用）。 / Text title (used when no `title_image`). |
| `title_color` | string `"r,g,b"` | `"1.0,0.86,0.55"` | 文字标题颜色。 / Title text color. |
| `title_image` | string | — | PNG 标题图路径；**存在时优先于 `title`**。保持宽高比，最大宽 60% / 最大高 20% 画面。 / PNG title path; **wins over `title` when present**. Drawn preserving aspect ratio (max 60% width / 20% height). |
| `buttons` | array | `[]` | 按钮数组；≥1 时启用主页面。 / Button list; ≥1 enables the main page. |
| `grayscale` | integer (signed byte `-128..127`) | `0` | **饱和度控制**：`0`=素材原本色调；负数去饱和（越负越灰，最小 `-128`=纯灰）；正数加饱和（越正越艳，最大 `+127`≈2× 饱和）。整屏后期处理。 / **Saturation control**: `0`=original; negative desaturates (down to `-128`=pure gray); positive saturates more (up to `+127`≈2×). Full-screen post-process. |

---

## `buttons[]` 字段 / Button fields

| 字段 Field | 类型 Type | 默认 Default | 说明 |
|---|---|---|---|
| `label` | string | `""` | 按钮文字。**为空则跳过绘制**（用于纯图片按钮）。 / Button text. **Empty ⇒ skipped** (use for image-only buttons). |
| `action` | string | `"start"` | 触发动作（见下）。 / Action (see below). |
| `align` | `"left"` \| `"center"` \| `"right"` | `"center"` | 水平对齐。**测试以中间为准。** / Horizontal alignment. **Center is the test default.** |
| `image` | string | — | 可选按钮图片（遗留图片按钮路径）。 / Optional button image (legacy image-button path). |
| `image_selected` | string | — | 选中态图片。 / Selected-state image. |
| `nine_slice` | object | — | 图片九宫格内边距 `{left,top,right,bottom}`。 / 9-slice insets for the image. |

### `action` 取值 / Action values

| 值 Value | 行为 Behavior |
|---|---|
| `start` | 开始新游戏（重新加载脚本 → 剧情）。淡出后切换。 / New playthrough (reload script → story). Switches after fade-out. |
| `quit` | 退出应用。淡出后关闭。 / Quit the app. Closes after fade-out. |
| `settings` | 打开设置覆盖层（音量 / 文字速度 / 字体缩放，自动保存）。直接切换。 / Open settings overlay (volume / text speed / font scale; auto-saved). Switches immediately. |
| `load` | 打开读档槽覆盖层。直接切换。 / Open save-slot picker. Switches immediately. |
| `continue` | 读取最新存档槽并进入剧情；无存档则忽略。 / Load newest save slot and enter story; ignored if none. |
| *(其他 any)* | 等同于 `start`。 / Treated as `start`. |

> 命中检测的热区为整行横向 `[w*0.10, w*0.90]`，与视觉对齐无关——左/中/右按钮点击都命中同一行。
> The hit area is the full-width row `[w*0.10, w*0.90]` regardless of `align` — left/center/right buttons all hit the same row.

---

## 操作方式 / Controls

- 键盘：↑ / ↓ 移动光标，Enter / Space 确认。 / Keyboard: ↑ / ↓ move, Enter / Space confirm.
- 鼠标：悬停移动光标；点击按钮确认。 / Mouse: hover moves the cursor; click confirms.
- 主页面入场与 `start`/`quit` 退场均有黑场淡入淡出（约 0.35s）。 / The page fades in on entry and fades out (to black) before `start`/`quit` (~0.35s).

---

## 溢出保护 / Overflow behavior

当按钮过多导致纵向堆叠超过屏幕高度的 78% 时，`btn_h` 与 `gap` 会**整体等比缩小**以适配屏幕。绘制与命中检测共用同一布局函数，因此点击始终与视觉一致。

When too many buttons would make the stack exceed 78% of the screen height,
`btn_h` and `gap` are **uniformly scaled down** to fit. Drawing and hit-testing
share one layout function, so clicks always match what is drawn.

---

## 示例 / Example

```json
{
  "title": "SunsetGal 视觉小说",
  "title_color": "1.0,0.86,0.55",
  "title_image": "assets/ui/title.png",
  "background": "assets/bg/BG.jpg",
  "bg_color": "0.02,0.03,0.06",
  "grayscale": 0,
  "buttons": [
    { "label": "开始游戏", "action": "start",    "align": "center" },
    { "label": "继续",     "action": "continue", "align": "center" },
    { "label": "设置",     "action": "settings", "align": "center" },
    { "label": "读档",     "action": "load",     "align": "center" },
    { "label": "退出",     "action": "quit",     "align": "center" }
  ]
}
```

纯文字标题（不配 `title_image`）：

Text-only title (omit `title_image`):

```json
{
  "title": "My Visual Novel",
  "title_color": "1.0,0.86,0.55",
  "background": "assets/bg/BG.jpg",
  "buttons": [
    { "label": "开始游戏", "action": "start", "align": "center" },
    { "label": "退出",     "action": "quit",  "align": "center" }
  ]
}
```

---

## Python 驱动主页面 / Python-driven main page

除了 JSON，你可以用**真正的 Python**写主页面。引擎内嵌 CPython 3.10；
当项目根下存在 `ui/main_page.py` 时，引擎在启动时执行它，并通过注入的
`sg_main` 模块收集标题、背景与按钮定义。**`ui/main_page.py` 优先于
`ui/main_page.json`**（两者只需存在一个；删掉其一即可切换配置方式）。

Besides JSON, you can write the main page in **real Python**. The engine embeds
CPython 3.10; when `ui/main_page.py` exists at the project root it is executed
at startup and populates the title/background/buttons through the injected
`sg_main` module. **`ui/main_page.py` takes precedence over `ui/main_page.json`**
(only one is required; delete either to switch config style).

### `sg_main` API

| 函数 Function | 说明 |
|---|---|
| `sg_main.set_title(text, color=None, image=None)` | 文字标题 / 颜色(`"r,g,b"` 或 `#RRGGBB`) / PNG 标题图（图片优先）。 / Text title / color / PNG title (image wins). |
| `sg_main.set_background(path=None, color=None)` | 背景图路径 / 纯色兜底(`"r,g,b"`)。 / Background image path / solid fallback. |
| `sg_main.set_grayscale(bool)` | 黑白画面开关（默认 `False`）。 / Black & white toggle (default `False`). |
| `sg_main.button(label, action="", align="center", on_click=None)` | 注册一个按钮。 / Register a button. |
| `sg_main.log(msg)` | 输出到引擎日志（便于调试）。 / Log to the engine console. |

`button()` 的 `align` 取值与 JSON 一致：`"left"` / `"center"` / `"right"`。
`action` 为内置动作字符串（`start` / `quit` / `settings` / `load` / `continue`）；
若提供 `on_click`（任意 Python 可调用对象），**其返回值决定点击后的行为**：

`button()`'s `align` matches JSON (`"left"` / `"center"` / `"right"`).
`action` is a built-in string (`start` / `quit` / `settings` / `load` / `continue`).
If `on_click` (any Python callable) is given, **its return value decides what
happens on click**:

| `on_click` 返回值 Return | 行为 Behavior |
|---|---|
| `"start"` / `"quit"` / `"settings"` / `"load"` / `"continue"` | 触发对应内置动作。 / Trigger that built-in action. |
| `""` 或 `None` | 留在主页面（回调已执行自定义逻辑）。 / Stay on the page (callback already ran custom logic). |
| `action` 字符串（无 `on_click` 时） | 直接作为动作。 / Used directly as the action. |

你可以在 `on_click` 里写**任意 Python**：日志、读写文件、调用 `sg.*` 等。

Inside `on_click` you may write **any Python**: logging, file I/O, calling `sg.*`, …

### 示例 / Example (`ui/main_page.py`)

```python
import sg_main

sg_main.set_title("SunsetGal 视觉小说", color="#FFFFD8A8")
sg_main.set_title_image("assets/ui/title.png")
sg_main.set_background("assets/bg/BG.jpg", color="0.05,0.04,0.12")
# 饱和度控制：0=原色调；负数变灰（如 -80）；正数变艳（如 60）
sg_main.set_grayscale(0)

def on_start():
    sg_main.log("玩家点击了「开始游戏」")
    return "start"          # 内置：开始新游戏

def on_about():
    sg_main.log("执行了自定义 Python，留在主页面")
    return None             # 留在主页面

sg_main.button("开始游戏", on_click=on_start)
sg_main.button("继续",     action="continue")
sg_main.button("设置",     action="settings")
sg_main.button("读档",     action="load")
sg_main.button("退出",     action="quit")
# sg_main.button("关于",   on_click=on_about)   # 取消注释体验「留在主页面」
```

---

## 相关文档 / See also

- `docs/MAINPAGE_HANDOVER.md` — 主页面 UI 专项工作交接（代码地图、验证、backlog）。
- `docs/AUTHORING.md` — 剧情脚本（`sg` 模块）作者语法。
- `templates/default_project/ui/main_page.json` — 脚手架默认配置。
