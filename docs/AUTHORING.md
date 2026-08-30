# SunsetGal 作者手册 / Authoring Guide

SunsetGal 的剧本是用 **真正的 Python 文件**（`script/main.py`）编写的。引擎内嵌了
CPython 3.10，并通过一个名为 `sg` 的原生模块把视觉小说的指令暴露给你。你写的就是
标准 Python —— 可以用函数、类、循环、`import` 自己的模块，等等。

> SunsetGal scripts are **real Python** files (`script/main.py`). The engine embeds
> CPython 3.10 and exposes a native `sg` module. You write standard Python — functions,
> classes, loops, and `import` of your own modules all work.

---

## 1. 项目结构 / Project layout

```
my_novel/
├── sg_project.json        # 项目元信息 (name / font / text_speed …)
├── ui/
│   ├── dialogue.json       # 对话框样式
│   └── main_page.json      # 主菜单按钮 (开始/继续/设置/读档/退出)
├── script/
│   └── main.py            # ★ 你的剧本 (作者语法在这里)
├── sg.pyi                 # 类型存根 (仅编辑器用，不参与运行)
├── assets/
│   ├── bg/                # 背景图
│   ├── character/         # 立绘
│   ├── audio/bgm/         # 背景音乐
│   └── audio/sfx/         # 音效
└── save/                  # 存档 (settings.json / slot_N.json) 运行时生成
```

资源路径在 `sg` 指令里**相对于项目根目录**书写，例如 `"assets/bg/room.jpg"`。
缺失的资源会回退为程序化纹理，所以即使还没放美术资源也能跑起来。

---

## 2. 作者语法核心：生成器协议 / The generator protocol

剧本是一个名为 `main()` 的 **生成器函数**。每一次 `yield sg.<交互指令>(...)` 都会把
剧本"暂停"在那一幕，引擎负责把画面呈现给玩家；当玩家点击推进（或做出选择）时，
引擎回调脚本，生成器从 `yield` 处继续往下跑。

```python
def main():
    sg.background("assets/bg/room.jpg")
    sg.show("assets/character/heroine.png", x=0.06, h=0.72)

    yield sg.say("小忆", "欢迎来到 SunsetGal。")
    yield sg.say("小忆", "这就是用 Python 写的剧本。")

    choice = yield sg.menu("你要去哪？", ["图书馆", "天台", "回家"])
    if choice == 0:
        yield sg.say("小忆", "我们去图书馆吧。")
    elif choice == 1:
        yield sg.say("小忆", "天台的晚风真好。")
    else:
        yield sg.say("小忆", "那明天见。")

    sg.end()
```

要点：
- **`sg.say` / `sg.menu` / `sg.wait` / `sg.fade_out` / `sg.fade_in` / `sg.shake` / `sg.transition` / `sg.call` / `sg.ret` / `sg.end`**
  是"交互指令"——必须 `yield`，它们会让剧本暂停。
- **`sg.background` / `sg.show` / `sg.play_bgm` / `sg.set_*` 等命令** 立即生效，**不要** `yield`。
- `yield sg.menu(...)` 会**返回**玩家选中的下标（`int`），据此分支剧情。
- 可以 `import` 自己的模块：`import characters` 或 `from utils import roll_dice`，
  因为引擎会把 `script/` 目录加入 `sys.path`。

### 2.1 非线性流程：label / jump / 循环 / 分支

VN 的核心往往是**可跳转、可复用**的剧情。`sg` 提供两类控制流：

**(a) 真正的 Python 控制流**（`if` / `for` / `while` / `def` / `import`）——
这些在 `main()` 里直接写即可，引擎的重放机制会原样重放它们（见 §5）。

**(b) 跨段落跳转：`sg.label(name)` + `sg.jump(name)`** ——
当你想从任意位置跳到某个"剧情锚点"（例如回到标题后的序章、跳到共通线），
用 label/jump 比把代码塞进函数再到处 `call` 更直观：

```python
def main():
    yield sg.say("旁白", "—— 序章 ——")
    sg.label("prologue")          # 标记跳转点（不暂停）

    yield sg.say("小忆", "今天也要加油。")
    choice = yield sg.menu("先做什么？", ["看书", "散步"])
    if choice == 0:
        yield sg.say("小忆", "去图书馆。")
    else:
        yield sg.say("小忆", "去公园。")

    # 无论上面走了哪条分支，都跳回序章重新来过（演示用）
    yield sg.jump("prologue")     # 跳转到 label("prologue") 之后继续执行
```

语义要点：
- `sg.label(name)` 是**无暂停标记**：引擎路过它时不会停下来，只记录下"这个名字
  对应在脚本重放序列里的位置"。
- `sg.jump(name)` 会**重启脚本并从顶部快进到目标 label**，因此确定性极强、
  也不依赖对"活生成器"做 pickle（存档/读档不会丢失跳转点）。
- `label` 名字只需在脚本内唯一；`jump` 到不存在的 label 会被引擎忽略并产生一条
  警告日志（脚本继续在原位置往下跑）。
- `sg.choice(...)` 与 `sg.menu(...)` **完全等价**，只是名字更贴近"选择"语义。

> Label/jump 与 Python 的 `if`/`for` 可混用：跳转只改变"剧本重放序列"从哪里
> 开始快进，之后仍按 `main()` 里的 Python 逻辑推进。

### 2.2 子程序：`sg.call(name)` + `sg.ret()`

如果你有一段剧情要**被多处复用、且调用后要回到原处继续**（例如每个结局前的
"告白演出"、反复出现的"回忆片段"），用 `sg.call` / `sg.ret` 最省事——
语义上等价于"带返回地址的 jump"：

```python
def main():
    yield sg.say("旁白", "今天是她转学来的第一天。")
    yield sg.call("flashback")            # 调用子程序，记下返回点
    yield sg.say("小忆", "那次海边……谢谢你。")   # 子程序结束后回到这里
    yield sg.end()

    sg.label("flashback")                 # 子程序锚点（不暂停）
    yield sg.say("小忆", "（回忆）那天浪很大。")
    yield sg.say("小忆", "（回忆）你递来了伞。")
    yield sg.ret()                        # 返回调用点之后
```

语义要点：
- `sg.call(name)` 与 `sg.jump(name)` 一样**重启脚本并快进到目标 label**，但会
  额外**记录返回地址**（即调用点之后的下一步）。
- `sg.ret()` 弹出返回地址，重启并快进回调用点之后，从那里继续执行。
- 调用可以**嵌套**（子程序里再 `call` 别的子程序），引擎用调用栈保存每一层
  返回地址，`ret()` 按后进先出逐层返回。
- `sg.end()` 只终止**主流程**；快进寻找 label 的过程中遇到 `end` 会被跳过，
  因此子程序可以安全地写在 `main()` 末尾（主流程 `end()` 之后）。
- 存档/读档会**重建调用栈**：在子程序里存档，读档后 `ret()` 依然能回到正确的
  调用点（返回地址随存档记录）。
- 与 `jump` 相同：`label` 名字在脚本内唯一；`call` 到不存在的 label 会被引擎
  忽略并产生一条警告日志（脚本继续在原位置往下跑）。

---

## 3. 完整 API 参考 / Full API reference

| 指令 | 签名 | 说明 |
| --- | --- | --- |
| `background` | `background(path)` | 设置背景图（立即） |
| `show` | `show(path, *, x=0.06, h=0.72, scale=1.0, z=0)` | 显示立绘（立即）；等价于写入名为 `"main"` 的槽（见 §3.1） |
| `hide` | `hide(name='main')` | 隐藏立绘（立即）；默认隐藏 `"main"` 槽，可指定任意命名槽 |
| `set_character_pos` | `set_character_pos(x, y, h=0.72)` | 覆盖 `"main"` 槽立绘位置（立即） |
| `char` | `char(name, path=None, *, x=0.06, y=0.0, h=0.72, scale=1.0, z=0)` | **Phase 6** 新建/更新一个命名角色槽：`name` 为槽名；`path` 为立绘（省略则只移动已有槽）；`x`/`y`/`h` 为归一化位置；`scale` 额外缩放；`z` 为图层深度（数值小=后排，大=前排） |
| `move_character` | `move_character(name, *, x=None, y=None, h=None, scale=None, z=None)` | **Phase 6** 仅更新某槽的部分字段（未给的保持原值） |
| `set_expression` | `set_expression(name, path)` | **Phase 6** 切换某槽立绘为 `path`（换表情/换姿） |
| `set_tint` | `set_tint(name, *, r=1.0, g=1.0, b=1.0, a=1.0)` | **Phase 6** 给某槽叠加着色（0..1 RGBA 乘法） |
| `anim` | `anim(name, frames, *, fps=8, loop=True)` | **Phase 6** 让某槽逐帧播放 `frames`（图片路径列表），`fps` 帧率，`loop` 是否循环；在引擎 `tick` 内推进，暂停自动冻结 |
| `stop_anim` | `stop_anim(name)` | **Phase 6** 停止某槽的逐帧动画（停在最后一帧） |
| `clear_characters` | `clear_characters()` | **Phase 6** 清空所有角色槽 |
| `say` | `say(who, text)` → *yield* | 一行对话 |
| `menu` | `menu(prompt, choices, *, var=None)` → *yield* | 选项菜单，返回选中下标。`var=` 关键字参数：把玩家选择的下标自动记入变量表（在重放/读档后也会重建），常用于条件分支 |
| `choice` | `choice(prompt, choices, *, var=None)` → *yield* | `menu` 的别名，语义等价 |
| `label` | `label(name)` | 标记跳转点（**立即生效，不暂停**） |
| `jump` | `jump(name)` → *yield* | 跳转到 `label(name)` 处，重放式实现 |
| `call` | `call(name)` → *yield* | 带返回地址的 `jump`：调用 `label(name)` 处的子程序，`ret()` 回到调用点 |
| `ret` | `ret()` → *yield* | 从子程序返回调用点之后继续（`return_` 为别名） |
| `end` | `end()` → *yield* | 结束剧本 |
| `play_bgm` | `play_bgm(path, *, volume=1.0, loop=True)` | 播放 BGM（立即）。`path` 可为 WAV/MP3/FLAC（原生解码）；OGG 需 Windows「Web Media Extensions」功能（压缩格式经 Media Foundation 解码为 PCM） |
| `stop_bgm` | `stop_bgm()` | 停止 BGM（立即） |
| `bgm_fade` | `bgm_fade(*, secs=1.0)` | 在 `secs` 秒内把当前 BGM 平滑淡出到静音，然后停止并释放句柄（立即触发，淡出过程不阻塞剧本）。详见 §11.5.1 |
| `bgm_fade_out` | `bgm_fade_out(*, secs=1.0)` | `bgm_fade()` 的别名（淡出并停止） |
| `bgm_crossfade` | `bgm_crossfade(path, *, secs=1.0, volume=1.0)` | **BGM 交叉淡入淡出**：旧 BGM 淡出的同时新 `path` 淡入（smoothstep 过渡，无硬切）；当前无 BGM 时退化为立即播放。详见 §11.5.1 |
| `apply_template` | `apply_template(path, *, fmt='auto')` | **场景模板**：一键套用多音乐 / 多场景 / 多人物快照——设置背景 + 显示多个立绘 + 交叉淡入其首支 BGM。支持 json/txt/cfg/binary/encrypted 五种格式（详见 §11.6） |
| `template_music` | `template_music(*, index=0)` | 在已套用模板的多曲列表中，交叉淡入 `music[index]`（默认第 0 首） |
| `template_next_music` | `template_next_music()` | 在已套用模板的多曲列表中循环切换到下一首并交叉淡入 |
| `save_template` | `save_template(path, *, fmt='json', name=None)` | **存档模板**：把当前场景（背景 + 立绘 + 正在播放的 BGM 列表）序列化为模板文件。格式 json/txt/cfg/binary/encrypted |
| `play_sfx` | `play_sfx(path, *, volume=1.0)` | 播放音效（立即）。`path` 同上支持压缩格式 |
| `set_volume` | `set_volume(vol)` | 主音量 0..1（立即） |
| `stop_audio` | `stop_audio()` | 停止所有音频（立即） |
| `wait` | `wait(secs)` → *yield* | 等待 N 秒 |
| `fade_out` | `fade_out(*, duration=0.5, r=0, g=0, b=0)` → *yield* | 淡出到颜色 |
| `fade_in` | `fade_in(*, duration=0.5)` → *yield* | 从黑淡入 |
| `shake` | `shake(*, duration=0.3, intensity=5.0)` → *yield* | 屏幕震动 |
| `transition` | `transition(kind, duration=0.5)` → *yield* | 场景转场 |
| `set_text_speed` | `set_text_speed(cps)` | 打字机速度 (字符/秒, 0=瞬时) |
| `random_int` | `random_int(lo=0, hi=100)` | 随机整数 |
| `random_float` | `random_float(lo=0.0, hi=1.0)` | 随机浮点 |
| `set_font` | `set_font(path, size=26.0)` | 运行时切换字体 |
| `set_window_title` | `set_window_title(title)` | 设置窗口标题 |
| `set_background_color` | `set_background_color(r, g, b)` | 背景色 0..1 |
| `get_window_size` | `get_window_size()` → `(w, h)` | 窗口尺寸 |
| `set_auto_advance` | `set_auto_advance(ms)` | 自动推进延迟 (ms, 0=关) |
| `set_var` | `set_var(name, value)` | 写入引擎变量表（立即；不影响重放——重放会重新执行每一条 `set_var`） |
| `get_var` | `get_var(name, default=0)` | 读取变量；未设置时返回 `default`（同步读取，不会暂停剧本） |
| `voice` | `voice(path, *, volume=1.0)` | 在专用语音通道上播放角色语音；新调用会自动替换正在播放的语音 |
| `play_voice` | `play_voice(path, *, volume=1.0)` | `voice` 的别名 |
| `screenshot` | `screenshot(path)` | 保存截图 |
| `get_script_path` | `get_script_path()` → `str` | 当前脚本路径 |
| `log` | `log(msg)` | 输出调试日志 |

> 编辑器自动补全：项目根目录的 `sg.pyi` 是 `sg` 模块的类型存根。`import sg` 在运行时
> 解析为引擎注入的原生模块；`sg.pyi` 只服务于 IDE 的类型提示。
>
> Editor autocomplete: `sg.pyi` at the project root is a type stub for the `sg` module.
> `import sg` resolves to the engine-injected native module at runtime; `sg.pyi` is only
> for IDE hints.
>
> 打包分发模式（运行时）：作者 `.py` 会被编译进 `game.pyd`（默认，zipimport 字节码容器）或 `game/`（可选 `--method cython`，真实 Cython `.pyd`），`sg` 同样由引擎自动注入模块命名空间，**无需**显式 `import sg`；明文 `.py` 仅作为 `--loose` 开发回退。详见 `docs/TECH_STACK.md`。

### 3.1 多角色分层场景（Phase 6）/ Multi-character layered scenes

引擎把"立绘"抽象为一组**命名角色槽（character slots）**。每个槽有：

- 一个名字（`"main"` / `"mei"` / `"lin"` …）
- 一张立绘 `path`、归一化位置 `x` / `y` / `h`、额外 `scale`、图层深度 `z`
- 可叠加的 `tint`（RGBA 乘法着色）
- 可播放的逐帧 `anim`（帧图列表 + 帧率 + 是否循环）

渲染时，引擎取**所有可见且有图的槽**，按 `z` **从小到大**排序（后排先画、前排后画），逐槽绘制并叠加各自的 `tint`。因此你可以让两个角色同屏、让某角色站前排，或让一个人换表情 / 挥手，而无需反复 `show`。

```python
def main():
    sg.background("assets/bg/BG.jpg")

    # 角色 A：梅（左，后排 z=0）
    sg.char("mei", "assets/character/char_a.png", x=0.26, h=0.9, z=0)
    yield sg.say("梅", "你来了。")

    # 角色 B：言（右，前排 z=1）—— 同屏分层
    sg.char("lin", "assets/character/char_b.png", x=0.60, h=0.9, z=1)
    yield sg.say("言", "我占好位置了。")

    # 换表情：梅换笑容立绘
    sg.set_expression("mei", "assets/character/char_a2.png")
    yield sg.say("梅", "（笑）")

    # 逐帧动画：言挥手（两张帧图循环）
    sg.anim("lin", ["assets/character/char_b1.png", "assets/character/char_b2.png"],
            fps=4, loop=True)
    yield sg.wait(2.0)        # 让挥手动画播放
    sg.stop_anim("lin")

    # 着色：给言加暖色调
    sg.set_tint("lin", r=1.0, g=0.85, b=0.8)
    yield sg.say("言", "（被晚霞染暖了些）")

    sg.hide("lin")            # 只隐藏言，梅仍在
    yield sg.say("梅", "……安静也挺好。")

    sg.clear_characters()     # 清空全部角色
    sg.end()
```

要点 / Notes：

- `sg.show(path, ...)` 是写入名为 `"main"` 的槽的**快捷方式**——旧脚本 `sg.show` / `sg.hide` 无需改动，`hide()` 现在隐藏的也是 `"main"` 槽。
- 槽状态都是引擎普通状态，存档 / 读档 / 重放会**确定性重建**每一帧的立绘、位置、着色与动画进度。
- 逐帧动画在引擎 `tick(dt)` 内按 `anim_fps` 推进，所以**暂停时自动冻结**（暂停不调用 `tick`）；恢复后从冻结帧继续。
- 动画只在 `frames` 长度 ≥ 2 且 `fps > 0` 时推进；`loop=True` 循环，`loop=False` 播到最后一帧停住。

> The engine models sprites as **named character slots**. Each slot has a name,
> a `path`, normalized `x/y/h`, an extra `scale`, a depth `z`, an optional `tint`,
> and an optional frame `anim`. At draw time the engine takes every visible
> non-empty slot, sorts by `z` ascending (back-to-front), and draws each with its
> own tint. `sg.show` is just a shortcut that writes slot `"main"`. Slot state is
> plain engine state, so save/load and replay rebuild it deterministically; frame
> animation advances inside `tick(dt)` and freezes on pause.

---

## 4. 一个完整示例 / A complete example

参见模板 `templates/default_project/script/main.py` —— 它逐条演示了上面的每个 API，
可直接复制改写。

---

## 5. 存档 / 读档 / Save & Load

剧本状态通过 **replay（重放）** 方式持久化：引擎记录"当前交互步数 `step`"和"已做出的
选项路径 `choice_path`"，读档时从脚本顶部重放到该步。这意味着：

- 你在 `main()` 里写的**任意 Python 控制流**（循环、递归、`if`）都会被原样重放。
- 存档发生在交互边界（一次 `say`/`menu`/…），所以随意在脚本里加状态即可。
- 玩家按 **F5** 快速存档；主菜单的「继续 / 读档」会从最近或指定存档位恢复。
- 设置（音量 / 文字速度 / 字体缩放）存于 `save/settings.json`，重启后自动应用。

---

## 6. 暂停菜单 / Pause menu

在剧情（Story 模式）下按 **Esc** 弹出暂停菜单：半透明黑幕覆盖当前场景（场景完全冻结
—— 打字机、orb 动画均停止），上方 6 个菜单按钮：

| # | 按钮 | 行为 |
| --- | --- | --- |
| 0 | 继续游戏 | 返回 Story，按 Esc 也直接继续 |
| 1 | 保存游戏 | 打开 9 槽存档选择器（Enter 写入，Esc 返回暂停） |
| 2 | 读取存档 | 打开 9 槽读档选择器（读取成功后进入 Story） |
| 3 | 设置 | 打开设置覆盖层（音量/文字速度/字体缩放） |
| 4 | 返回主菜单 | 淡出到标题页并重置剧本（与主页面"开始"逻辑相同） |
| 5 | 退出游戏 | 淡出后关闭窗口 |

要点：
- 暂停时 `script.tick()` **不会**被调用，所以"游戏"完全冻结；从暂停返回的
  Resume 之后，剧情会从被冻结的同一交互点继续。
- 从暂停菜单进入「设置 / 读取存档 / 保存游戏」后按 **Esc** 会返回**暂停菜单**
  （而不是主页面），保持暂停状态不被打断。
- 鼠标点击支持：暂停按钮的命中几何走 `ui_geometry.h::pause_button_at`，
  与绘制严格一致，并有 Catch2 单测覆盖。
- **F5** 仍可在 Story 模式下快存到槽 1。

> The pause menu freezes the story (no `script.tick()` while paused) and exposes
> a vertical stack of six buttons (resume / save / load / settings / title / quit).
> Esc resumes directly. Sub-overlays (save/load/settings) entered from the pause
> menu return to the pause menu on Esc, not the title screen.

### 无头验证 / Headless verification

```bash
# 强制启动即进入暂停模式，配合 --shot 截图验证覆盖层
bin/run.exe <project_dir> --loose --pause --shot out.png --frames 8
```

`--pause` 跳过主页面并直接以 Pause 模式启动第 1 帧（Application init 时已
`tick()` 一次，所以背景/立绘已就位），便于 CI/截图测试暂停层渲染。

---

## 7. 作者配置自由度 / Author configuration freedom

`sg_project.json` 顶层的配置键决定窗口与输入行为。**优先级链：CLI 旗标 >
配置文件 > 代码默认**。

### window —— 窗口外观

```json
"window": { "title": "My Visual Novel", "width": 1280, "height": 720,
            "vsync": true, "bg_color": "#05070F" }
```

| 键 | 默认 | 说明 |
| --- | --- | --- |
| `title` | "SunsetGal" | 窗口标题 |
| `width` / `height` | 1280 / 720 | 逻辑窗口尺寸（per-monitor DPI 感知，跨显示器保持） |
| `vsync` | true | 垂直同步；CLI `--novsync` 覆盖 |
| `bg_color` | 引擎默认 | 清屏背景色（hex `#RRGGBB`） |
| `fullscreen` | false | 启动时是否直接以**无边框全屏**打开（覆盖整个主显示器，原生分辨率）；玩家仍可随时按 F11 或打开设置面板里的「全屏」开关切回窗口。CLI `--fullscreen` / `--windowed` 覆盖此值。**优先级：CLI 旗标 > `window.fullscreen` > 玩家上次选择（持久化）> 默认窗口**。作者显式设置此键时总是覆盖玩家记忆值 |

### keys —— 键位绑定表（KeyBindings）

```json
"keys": { "advance": ["Enter", "Space", "Z"], "advance_click": true,
          "cancel": "Esc", "up": "Up", "down": "Down", "left": "Left", "right": "Right",
          "page_prev": "PageUp", "page_next": "PageDown",
          "quick_save": "F5", "quick_load": "" }
```

- 支持的按键名：Enter/Return、Space、Esc、Tab、Backspace、Delete、Insert、Home、
  End、PageUp/PageDown、方向键、F1–F12、A–Z、0–9（大小写不敏感）。
- 每个绑定接受字符串或字符串数组（任一命中即触发）；**空串解绑**该功能。
- `advance_click: false` 关闭鼠标左键推进对话（默认 true，且仅命中对话框才推进）。
- `quick_save` / `quick_load`：Story 模式一键快速存/读档（默认 F5 / 未绑定）。
- 引擎由 `runtime/src/ui_keys.h::KeyBindings` 表驱动（解析 + 默认值），
  作者无需改 C++。

### auto_advance —— 自动推进

```json
"auto_advance": 3.0
```

`>0` 时每行对话在该秒数后自动推进（仅在打字机完成后计时；任何手动推进——
点击或按键——都会重置计时器）。`0`（默认）关闭自动推进。

### font_size —— 字体缩放

```json
"font_size": 26
```

对话与覆盖层 UI 的基础字号；未配置时引擎按窗口高度自动缩放。

### keys —— 玩家侧自由度（Phase G2）

`keys` 对象除了基础输入绑定外，新增三个面向玩家的键位（与 `advance`/`cancel`/方向键共享同一配置表，配置/优先级链完全一致）：

| 键名 | 默认 | 行为 |
|---|---|---|
| `skip` | `Tab` | 切换快进模式——只跳过已读行，遇未读行/菜单/流结束自动关闭 |
| `skip_hold` | `Ctrl` | 按住临时快进（用 `GetAsyncKeyState` 轮询，每帧检测） |
| `history` | `H` | 打开历史台词面板（↑↓ 翻看，Enter 跳回，Esc 返回） |
| `fullscreen` | `F11` | 玩家随时切换**无边框全屏 / 窗口**；设为 `""` 即**禁用**该切换——同时隐藏设置面板里的「全屏」开关行（作者仍可借 `window.fullscreen` 强制初始全屏） |

```json
"keys": {
  "skip":      "Tab",          // 切换（数组 = 多键，"空"=解绑）
  "skip_hold": "Shift",        // 按住（可改为 Shift/Alt/单字母）
  "history":   "H",            // 历史面板入口
  "fullscreen": "F11"          // 全屏切换；"fullscreen": "" 彻底禁用玩家切换
}
```

快进判定的"已读"集合在玩家实际看到每行交互时由引擎自动标记；存档加载
（`replay_to`）/ 跳转（`jump`）/ 子程序调用（`call`）的快进经过的行**不**
标为已读——避免读档后快进直接冲过新内容。已读集合在退出时持久化到
`<project>/save/read_flags.json`，下次启动自动恢复。

> 顶部段落 "Top-level `sg_project.json` keys ..." 的描述现在还差 `skip`/
> `skip_hold`/`history` 三个键，本节集中说明。

> Top-level `sg_project.json` keys give every project its own window and
> input behavior: `window` (title / size / vsync / bg_color / `fullscreen`),
> `keys` (a `KeyBindings` table — see *keys — player freedom* below for
> `skip` / `skip_hold` / `history` / `fullscreen`), `auto_advance` (seconds
> per line, 0 = off), and `font_size`. Precedence is
> CLI flag > config > code default, so `run.exe my_novel --width 1920 --height 1080`
> overrides the manifest without editing it. The player's F11 fullscreen
> toggle can be disabled by setting `"keys": { "fullscreen": "" }`.

---

## 8. UI 文字自定义 / Customizing UI text

运行时界面（暂停菜单、设置、读档/存档选择器）的所有文字都通过统一文字表
`UiStrings`（`runtime/src/ui_strings.h`）查询，项目在 `sg_project.json` 的
**`ui_strings`** 对象里按 key 覆盖即可；未配置的 key 沿用内置默认值（中文）：

```json
{
  "ui_strings": {
    "pause.title":    "PAUSED",
    "pause.continue": "Resume",
    "pause.hint":     "ESC to resume"
  }
}
```

规则：
- **空字符串是有效覆盖**——把某条文字清空（例如 `"pause.hint": ""`）就不会绘制，
  默认的键盘提示语（`↑↓ 选择 …`）在默认配置里就是空，所以开箱不显示。
- JSON 里的未知 key 被忽略；运行时查询未知 key 返回空串，不会崩溃。
- 存档槽位标签支持占位符 `{slot}` / `{step}` / `{time}`。

完整 key 表（`section.name` → 默认值）：

| key | 默认值 |
| --- | --- |
| `settings.title` | 设置 |
| `settings.master_volume` / `settings.percent` | 主音量 / % |
| `settings.text_speed` / `settings.cps` / `settings.text_speed_default` | 文字速度 / cps / 默认 |
| `settings.font_scale` / `settings.scale_suffix` | 字体缩放 / x |
| `settings.hint` | （空） |
| `load.title` | 读取存档 |
| `load.slot_format` | 槽 {slot}  [步 {step}]  {time} |
| `load.slot_empty` | 槽 {slot}  (空) |
| `load.hint` | （空） |
| `pause.title` / `pause.continue` / `pause.save` / `pause.load` / `pause.settings` / `pause.mainmenu` / `pause.quit` | 暂停 / 继续游戏 / 保存游戏 / 读取存档 / 设置 / 返回主菜单 / 退出游戏 |
| `pause.hint` | （空） |
| `save.title` | 保存游戏 |
| `save.slot_format` / `save.slot_empty` | 槽 {slot}  [步 {step}]  {time} / 槽 {slot}  (空) |
| `save.hint` | （空） |

主菜单（标题页）的按钮与标题文字不走这张表——它们由 `ui/main_page.py` 或
`ui/main_page.json` 定义，直接编辑那两个文件即可自定义。

> All runtime UI strings (pause menu, settings, save/load pickers) resolve
> through a single `UiStrings` table overridable per-project via the
> `ui_strings` object in `sg_project.json`. Empty overrides clear a string
> (the default keyboard hints are empty). Title-screen buttons/title live in
> `ui/main_page.py` / `ui/main_page.json` instead.

---

## 9. Python 版本兼容 / Python version compatibility

- 引擎内嵌 **CPython 3.10**（即编译时链接的 `python310.dll`）。你编写的剧本运行在
  这套 3.10 标准库之上，因此可以使用截至 3.10 的全部语言特性。
- 构建引擎时，`find_package(Python3)` **没有**上限版本限制，因此开发机安装
  Python 3.10 / 3.11 / 3.12 均可编译；但**运行时**固定使用随引擎分发的 3.10 解释器，
  以保证嵌入式 ABI 一致。
- 分发时引擎会自带 `python/` 目录（含 `python310.dll` + `Lib/`），无需玩家机器安装
  Python。详见 `docs/HANDOVER.md` 的"Self-contained Python distribution"小节。

> The engine embeds CPython 3.10. Authored scripts run on the 3.10 stdlib. Building
> supports Python 3.10+; the shipped runtime is pinned to the 3.10 interpreter it was
> linked against (embedded ABI stability). Distribution ships a self-contained
> `python/` folder so end users need no Python install.

---

## 10. 上手步骤 / Quick start

```bash
# 1. 用 CLI 生成新项目脚手架
sunset-gal make my_novel
cd my_novel

# 2. 编辑剧本（这就是你在写的 .py 文件）
notepad script/main.py        # 或你喜欢的 Python IDE

# 3. 打包分发（生成 game.pyd + assets.rpa），然后运行
sunset-gal package .
sunset-gal run .

# 3b. （可选）更强混淆：把 .py 经 Cython 编译为真实 .pyd 扩展模块
#     产出 game/ 目录（game/script/main.pyd、game/ui/main_page.pyd …）而非
#     字节码容器 game.pyd。需要宿主机装有 Cython + MSVC；默认仍是 game.pyd。
sunset-gal package . --method cython
```

用 `sg.pyi` 获得自动补全：在 VS Code 里打开项目根目录即可；PyCharm 会自动把根目录的
`sg.pyi` 识别为 `sg` 模块的存根。

---

## 11. 近期新增功能 / Recent additions (Phase G3)

### 11.1 脚本变量 + 条件分支 / Script variables & branching

引擎在 `ScriptHost` 内维护一张可变变量表（`std::map<std::string,long>`）：

```python
sg.set_var("affection", 1)
say("小忆", "今天的晚霞真好看。")
choice = yield from sg.menu(
    "你怎么做？",
    ["点头微笑", "别过头", "拉起她的手"],
    var="reaction",   # 选中下标自动写入变量
)
if sg.get_var("affection") >= 3 and sg.get_var("reaction") == 2:
    yield from sg.say("言叶", "……谢谢你。")
```

要点 / Notes:

- **重放不变式**：`set_var` 是同步副作用，不会插入步骤；脚本从顶部重放时会**自然地**
  重新执行每一条 `set_var`，因此存档**无需**单独持久化变量表——重放即重建。
- **`menu(var=name)`** 把选中下标写回变量表（同样的同步副作用），分支判断可以在之后
  任意位置用 `if sg.get_var(...)` 触发。
- **`jump()` 的快速推进语义**：跳转目标脚本段会重启并强制在第一个菜单处选第一个选项；
  因此**不要**在跳转目标里依赖 `menu(var=)` 记录——它会被覆盖。如果一定要写分支，
  走 `label` + 顺序执行而不是 `jump`。
- `get_var(name, default=0)` 是同步读取，不会暂停剧本；`set_var(name, value)` 也不暂停。
  这两个都对应 `step_generator` 里的 `setvar` interaction 分支，step index 不会推进。

### 11.2 Skip 策略切换 / Skip policy (Settings)

设置面板新增第 3 项 **Skip Mode**（`settings.skip_mode`）：

- `0` — 只跳过已读行（默认，按玩家既有的「Read flags」策略）
- `1` — 跳过所有行（无论是否已读）

写入 `save/settings.json`（与 `master_volume` / `text_speed` / `font_scale` 一起持久化）。
UI 文本可在 `sg_project.json#ui_strings` 中用 `settings.skip_mode` / `settings.skip_mode_read`
/ `settings.skip_mode_all` 三个键覆盖。

### 11.3 快速存档 / 读档 Toast / Quick-save & quick-load toast

默认键位 F5（quick-save） / F9（quick-load）。每次触发后顶部会浮出一条 2 秒自动淡出的
toast 提示，告知结果（"快速存档" / "快速读档" / "无存档"），按键反馈更直观。

- UI 文本键：`toast.quick_save` / `toast.quick_load` / `toast.no_slot`
- 按键绑定键：`keys.quick_save` / `keys.quick_load`

### 11.4 主菜单"继续游戏" / Continue button on the main page

主菜单新增 **继续游戏** 按钮：当 `save/` 目录里存在任意已用存档（`newest_slot() != -1`）
时出现，点击后从最新的存档继续。模板默认按钮表已包含此按钮（如有自定义 `ui/main_page.json`
的旧项目，请手动把按钮顺序里加上 `action="continue"` 的条目）。

### 11.5 语音通道 / Voice channel

`sg.voice("assets/voice/scene01_line03.ogg")` 在专用语音通道上播放：

- 与 BGM / SFX 相互独立，可与 BGM 叠加
- 再次调用时自动替换当前正在播放的语音
- 接受 WAV / MP3 / FLAC / OGG（同 BGM/SFX 的解码规则）
- 主音量（`set_volume`）同时作用于语音

读作"为这一句台词配音"——不建议在音乐段塞入语音，因为播放通道是互斥的（每次调用
都会替换）。如果需要 BGM + 语音 + 旁白三轨并行的更复杂调度，请在脚本里用 `play_bgm`
+ `voice` + `play_sfx` 三路分别管。

### 11.5.1 音画同步淡入淡出（P2 音频半边）/ Audio fade & BGM cross

BGM 的最终音量由运行时的**单一调制源**统一计算，叠加在命令音量
（`play_bgm` 的 `volume` × 主音量）之上。这样四类效果互不打架，也不会被某次
`play_bgm` 直接覆盖：

```
最终 BGM 音量 = 命令音量 × duck × transition × crossfade × fade_out
```

`crossfade` 是双轨因子：旧 BGM 用 `(1 - s)`、新 BGM 用 `s`（s 为 smoothstep
进度 0→1）。其余三个因子同时作用于两轨。

| 因子 | 触发条件 | 行为 |
| --- | --- | --- |
| `duck`（自动闪避） | `voice(...)` 播放时 | BGM 在约 50 ms 内指数平滑地压到 **0.35×**；语音播完后自动恢复到满音量。作者无需任何调用 |
| `transition`（转场同步） | `fade_out` / `fade_in`（向黑场淡入淡出）进行中 | BGM 跟随画面：淡出到黑时同步沉到静音，从黑淡入时同步升回。背景 **crossfade** 转场不压 BGM（它不携带黑场帧，压低会听起来像"切歌"） |
| `crossfade`（`sg.bgm_crossfade`） | `sg.bgm_crossfade(path, secs=1.0, volume=1.0)` | 旧 BGM 淡出的同时新 `path` 从静音淡入，用 smoothstep 过渡**无硬切**；过渡结束自动 `stop` + 释放旧句柄并把新曲提升为主 BGM。当前无 BGM 时退化为立即播放 |
| `fade_out`（`sg.bgm_fade`） | `sg.bgm_fade(secs=1.0)` | 在 `secs` 秒内用 smoothstep 把 BGM 平滑淡出到静音，**结束即自动 `stop` + 释放句柄**。`sg.bgm_crossfade` 会顶掉进行中的 `fade_out` |

**用法示例**

```python
# 一句角色语音响起时，BGM 自动压低；语音结束自动恢复（无需手写）
yield sg.voice("assets/voice/scene01_line03.ogg")

# 切场景：画面淡出到黑的同时，BGM 同步沉下去
yield sg.fade_out(duration=0.6)
yield sg.background("assets/bg/night.png")
yield sg.fade_in(duration=0.6)   # BGM 随画面一起回来

# 进标题画面：把 BGM 淡出并停掉
sg.bgm_fade(secs=1.2)            # 立即触发，不阻塞；淡出完成后自动停止
yield sg.wait(1.2)               # 若需等它结束再继续，可显式 yield 等待

# 在两段 BGM 之间做交叉淡入淡出（无硬切、无黑场）
sg.bgm_crossfade("assets/bgm/battle.ogg", secs=2.0, volume=0.8)
# 旧 BGM 在 2 秒内沉到静音，battle.ogg 同时升到 0.8×，过渡结束旧曲自动停掉
```

**要点**

- `sg.bgm_crossfade()` 是**立即触发、不暂停**的：过渡在后台逐帧推进，剧本继续往下跑。要等它结束，自己 `yield sg.wait(secs)`。
- 交叉淡入淡出进行中若又 `play_bgm(...)` / `stop_bgm()`，会清掉进行中的交叉并把旧 + 新两轨都停掉，从干净状态重新起播。
- `sg.bgm_fade()` 与 `sg.bgm_crossfade()` 互斥：后者会顶掉前者；前者只作用于当前主 BGM，不影响正在进行的 crossfade 新曲。
- 闪避（duck）、转场同步、crossfade、fade_out 都只用指数平滑 / smoothstep 驱动 `SetVolume`，每帧仅在数值真正变化时才写声卡，无额外开销。
- 无音频环境（`--no-audio`）下全部跳过，命令队列照常清空，不影响无头验证。

### 11.6 CLI 静态检查器 / `sunset-gal check`

```bash
sunset-gal check my_novel/
```

对项目目录做三项静态校验，**不执行**项目代码：

1. **Manifest schema** — `sg_project.json` 顶层结构（`window` / `keys` / `auto_advance` /
   `font_size` / `ui_strings` / `slot_bg`），未识别的顶层键会被警告。
2. **Python AST** — `script/` 与 `ui/` 下的所有 `.py` 走 `ast.parse()` 解析（语法错误
   会立即报错并附行号）。
3. **资源引用扫描** — 对 `assets/` 下 loose 文件做正则匹配：
   `sg.background(...)` / `sg.show(...)` / `sg.play_bgm(...)` / `sg.play_sfx(...)` /
   `sg.voice(...)` 中提到的文件名若未在 loose 或打包产物里找到，会列在报告里。

退出码：`0` = 通过；`1` = 至少一项失败。脚本实现见 `scripts/check_project.py`，复用
已打包的 `runtime/python/` 解释器，不依赖开发机 Python。

### 11.6 场景模板（多音乐 / 多场景 / 多人物）/ Scene templates

一个**场景模板**是一份小型「场景快照」：背景图 + 多个立绘槽（多人物）+ 一组 BGM 曲目
（多音乐，单总线交叉淡入）。它让作者用一行调用就能把整个舞台摆好，或把当前舞台存成模板
文件反复调用——非常适合「多音乐、多场景、多人物」的叙事。

引擎是「当前场景」的**唯一真相源**（`Impl::bg` / `Impl::chars_` / 当前 BGM），因此
`save_template()` 只是把这份状态序列化出来，无需运行时参与；`apply_template()` 也只改写
这套状态，由运行时每帧照常消费。

#### 11.6.1 模板数据结构

```text
name        : 模板名（save_template 时若未指定取当前模板名，否则 "snapshot"）
background  : 背景图路径
characters  : [ { name, path, x, y, scale } ]   # 多人物：不同 name 的立绘槽同时显示
music       : [ { path, volume } ]              # 多音乐：单总线，用交叉淡入在曲目间切换
```

- `characters` 的 `name` 是**槽位名**（如 `alice` / `bob`），不同名字的槽位在 `apply_template`
  后**同时渲染**，实现多人物同屏；`path` 是该槽位的立绘图，`x/y/scale` 决定位置与大小。
- `music` 是一组曲目。`apply_template` 时交叉淡入第 0 首；之后用 `template_music(index)`
  或 `template_next_music()` 在曲目间循环交叉切换。

#### 11.6.2 五种格式（直接调用）

`apply_template(path, fmt='auto')` 的 `fmt` 可显式指定，省略时按**扩展名 + 魔数 + 内容**自动嗅探：

| 格式 | 扩展名 | 说明 |
| --- | --- | --- |
| JSON | `.json` | 标准 JSON（`{name, background, characters[], music[]}`） |
| 纯文本 | `.txt` | `KEY: value` 行式：`NAME` / `BG` / `CHAR: <name> <path> <x> <y> <scale>` / `MUSIC: <path> <volume>` |
| 非常规 | `.cfg` | `ident(args)` 方言：`[SGTEMPLATE]` 段 + `name(...)` / `bg(...)` / `char(name,path,x,y,scale)` / `music(path,volume)` |
| 二进制 | `.bin` | `SGBI` 小端结构化块（name/bg 长度前缀 + 字段定长） |
| 加密 | `.xor` / `.sgtp` | `SGTP` 信封：头部 `magic+version+crc32`，载荷为 XOR 加密的二进制块（与 `vpk` 同源混淆方案） |

> 加密与二进制：`.bin` 是明文二进制；`.xor` 是「二进制块」再套一层 **XOR（密钥随字节位置 =
> `(0x5A + pos*31 + 7) & 0xFF`）+ CRC32** 信封，解密后经 CRC 校验。两种格式内部字节完全一致，
> 因此 `.xor` 只是 `.bin` 的加密形态，`apply_template` 对二者解析出的场景完全相同。

#### 11.6.3 用法示例

```python
# 一键套用「晨光三重奏」场景（背景 + 三人立绘 + 首支 BGM 交叉淡入）
sg.apply_template("templates/dawn_trio.json")        # 也可 .txt / .cfg / .bin / .xor
yield sg.wait(1.0)

# 多音乐：在模板的曲目列表里切换（单总线，交叉淡入，无硬切）
sg.template_music(index=1)        # 切到第 2 首
yield sg.wait(2.0)
sg.template_next_music()          # 循环切下一首
yield sg.wait(2.0)

# 存档模板：把当前舞台存成任意格式，供以后直接 apply_template 调用
sg.save_template("templates/my_scene.json")          # 或 fmt='txt'/'cfg'/'binary'/'encrypted'
```

仓库内置示例：`templates/default_project/templates/dawn_trio.{json,txt,cfg,bin,xor}`
（五格式同源，演示多音乐 / 多场景 / 多人物）。重新生成二进制 / 加密示例用同目录的
`make_templates.py`。

### 11.7 美术优化样式表 `assets/style.css` + 设置里的复选栏 / Cosmetic CSS & effect checkboxes

引擎支持一份**纯外观**的 CSS 子集文件 `assets/style.css`，让作者 / 玩家对画面观感做整体调优。
它**只影响画面**，绝不参与任何游戏逻辑判定——剧情分支、选项、存读档、已读标记、变量、音频、
快进策略等都与它无关。渲染器是它唯一的消费者。

#### 11.7.1 文件位置与解析规则

- 路径：项目根目录下的 `assets/style.css`（`run.exe` 通过 `ResourceArchive` 读取，
  走 loose / `assets.rpa` / `assets.vpk` 同一套资源优先级）。
- 解析是**尽力而为**：写错的规则只会被跳过并打一条 `warn` 日志，运行时不会崩溃。
- 未知选择器 / 未知属性一律忽略。

#### 11.7.2 支持的语法子集

```css
/* 背景 + 立绘的整体后处理滤镜（整屏一次性生效）。sprites 与 background 同义，
   可单独为立绘层覆盖滤镜。 */
background {
    filter: brightness(1.05) contrast(1.02) saturate(1.10)
            sepia(0.0) vignette(0.22) scanlines(0.0);
}
sprites { filter: saturate(1.10); }

/* 对话框配色（全部可选）。不写则沿用引擎内置的紫色玻璃质感。 */
ui.dialogue {
    color: #f3f0ff;        /* 对话文字颜色   */
    box-bg: #14101e;       /* 对话框渐变底色 */
    box-border: #6a3ea8;   /* 对话框描边辉光 */
}
```

`filter` 支持的滤镜函数与取值范围：

| 函数 | 范围 | 含义 |
| --- | --- | --- |
| `brightness` | 0..2 | 亮度倍率（1 = 不变） |
| `contrast` | 0..2 | 对比度（1 = 不变） |
| `saturate` | 0..2 | 饱和度（1 = 原色；0 = 灰度） |
| `sepia` | 0..1 | 棕褐色调强度 |
| `vignette` | 0..1 | 暗角强度 |
| `scanlines` | 0..1 | 扫描线强度 |
| `hue-rotate` | 0..360 (deg) | 色相旋转（绕亮度轴，0 = 不变） |
| `grayscale` | 0..1 | 额外去饱和（叠加在 `saturate` 之上） |
| `invert` | 0..1 | 颜色反相强度（作用于最终成片） |

> 上述九种滤镜全是**纯装饰**后处理，由 D3D12 单次全屏 pass 应用，绝不参与任何游戏
> 逻辑判定。`brightness` / `contrast` / `saturate` 三项为**连续**值，仅由 `assets/style.css`
> 作者定义（无玩家开关）。其余六项——`vignette` / `sepia` / `scanlines` / `hue-rotate` /
> `grayscale` / `invert`——除 CSS 基线外，还在设置面板里暴露**玩家复选栏**开关
> （受 `sg_project.json` `art_filters` 作者默认值影响；玩家手动切换后写入 `save/settings.json`）。

颜色支持 `#rgb` / `#rrggbb` / `rgb(r,g,b)` / `rgba(r,g,b,a)` 四种写法。

#### 11.7.3 设置面板里的复选栏 / Effect checkboxes

设置面板新增**七类**复选栏（勾选框）：

1. **全屏**（原滑块项改造成复选栏；仅当作者在 `sg_project.json` 里保留
   `keys.fullscreen` 绑定时出现）。
2. **暗角 Vignette**（`fx_vignette`）
3. **棕褐 Sepia**（`fx_sepia`）
4. **扫描线 Scanlines**（`fx_scanlines`）
5. **色相旋转 Hue-rotate**（`fx_hue`）
6. **灰度 Grayscale**（`fx_grayscale`）
7. **反色 Invert**（`fx_invert`）

勾选某一项即开启对应效果：强度优先取自 `assets/style.css` 里的数值，若作者没写则该效果用
内置默认强度（暗角 0.5 / 棕褐 0.5 / 扫描线 0.35 / 色相旋转 15° / 灰度 1.0 / 反色 1.0）；
取消勾选则该效果强制为 0。这六项美术开关与 `brightness` / `contrast` / `saturate` 三项是
**叠加**关系——CSS 提供基线，复选栏做"开/关"层，二者都只改画面、不碰逻辑。

> 当复选栏很多、一屏放不下时（如 720px 窗口下全屏开启时共 12 行），设置面板会**自动滚动**：
> 键盘 ↑↓ 移动选中项时列表跟随滚动保持光标可见；**鼠标滚轮**直接拨动光标（每滚一格
> `WM_MOUSEWHEEL` 消息算一格光标位移，快速拨动自动累加），列表同样跟随滚动；鼠标点击
> 始终命中当前可见行。

复选栏状态持久化在 `save/settings.json` 的 `fx_vignette` / `fx_sepia` / `fx_scanlines` /
`fx_hue` / `fx_grayscale` / `fx_invert` 六个布尔字段里，重启后自动恢复。

#### 11.7.4 作者在 `sg_project.json` 里的默认值 / Author defaults

作者可在 `sg_project.json` 里用顶层 `art_filters` 对象预设玩家复选栏的**初始**状态
（仅在玩家**首次运行**、即尚无 `save/settings.json` 时生效）：

```json
{
  "art_filters": {
    "vignette":  true,
    "sepia":     false,
    "scanlines": false,
    "hue":       false,
    "grayscale": false,
    "invert":    false
  }
}
```

- 六个键名 `vignette` / `sepia` / `scanlines` / `hue` / `grayscale` / `invert` 一一对应
  面板里的六个美术复选栏（布尔）。
- 首次运行：玩家六个复选栏以作者默认值打勾/不打勾；若该效果在 CSS 里没写强度，
  则套用内置默认强度（上表）。
- 玩家一旦手动切换任一复选栏，其选择写入 `save/settings.json`，**此后作者的默认值不再覆盖**。
- 纯装饰，绝不参与任何游戏逻辑判定（呼应"禁止 CSS 介入判定"约束）。

#### 11.7.5 i18n 键

| key | 默认值（zh / en） |
| --- | --- |
| `settings.vignette` | 暗角 / Vignette |
| `settings.sepia` | 棕褐 / Sepia |
| `settings.scanlines` | 扫描线 / Scanlines |
| `settings.hue` | 色相旋转 / Hue Rotate |
| `settings.grayscale` | 灰度 / Grayscale |
| `settings.invert` | 反色 / Invert |

> 这一节是 2026-08-30 阶段的快照。前面 §1–§10 的 API 描述在历史版本里仍然有效——
> 新功能只做加法，不替换既有语义。
