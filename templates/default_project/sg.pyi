# sg.pyi — SunsetGal 内嵌脚本 API 的类型存根 (type stubs)
#
# 本文件**不会**在运行时被执行。引擎会把一个原生的 `sg` 模块注入到脚本的
# 全局命名空间，因此你可以直接写 `sg.say(...)` 而无需 `import sg`。
# 这个存根的唯一作用是让编辑器（VS Code / PyCharm / Pylance）在编写
# 真正的 `.py` 文件时提供自动补全与类型检查。
#
# SunsetGal 作者语法（authoring syntax）：
#
#     def main() -> Iterator[Interaction]:
#         yield sg.say("旁白", "你好。")
#         choice = yield sg.menu("要选择什么？", ["A", "B"])
#
# 每一个 `yield sg.<交互指令>(...)` 都会把脚本暂停，直到玩家推进；
# 而 `sg.<命令>(...)`（不 yield）则会立即生效。

from typing import Any, Iterator, List, Tuple

# 引擎交互对象的占位类型（opaque interaction value yielded to the engine）。
Interaction = Any

# ---------------------------------------------------------------------------
# 场景 / 立绘
# ---------------------------------------------------------------------------

def background(path: str) -> None:
    """设置背景图片路径（相对项目根目录，或绝对路径）。立即生效。"""

def show(path: str, *, x: float = 0.06, h: float = 0.72) -> None:
    """显示立绘。x 为水平位置 (0..1，左对齐比例)，h 为高度比例 (0..1)。"""

def hide() -> None:
    """隐藏当前立绘。"""

def set_character_pos(x: float, y: float, h: float = 0.72) -> None:
    """覆盖立绘位置 (x, y, h 均在 0..1)。"""

# ---------------------------------------------------------------------------
# 对话 / 菜单（交互指令，需 yield）
# ---------------------------------------------------------------------------

def say(who: str, text: str) -> Interaction:
    """一行对话。`who` 为说话者名称（可空字符串）。"""

def menu(prompt: str, choices: List[str]) -> Interaction:
    """选项菜单。yield 后返回玩家所选下标 (int)。"""

def choice(prompt: str, choices: List[str]) -> Interaction:
    """menu() 的别名。"""

def label(name: str) -> Interaction:
    """标记一个跳转目标（yield 此值，不暂停脚本）。配合 sg.jump() 使用。"""

def jump(name: str) -> Interaction:
    """跳转到指定 label（yield 此值）。引擎会重启脚本并快进到该 label。"""

def call(name: str) -> Interaction:
    """调用一个以 label 标记的"子程序"（yield 此值）。引擎记录返回点后跳转，
    等价于 jump，但可用 sg.ret() 回到调用处之后。"""

def ret() -> Interaction:
    """从 sg.call() 调用的子程序返回（yield 此值），回到调用点之后的交互。
    `return` 是 Python 关键字，故 API 命名为 sg.ret()（另提供 sg.return_() 别名）。"""

def return_() -> Interaction:
    """sg.ret() 的别名。"""

def end() -> Interaction:
    """结束脚本。"""

# ---------------------------------------------------------------------------
# 音频
# ---------------------------------------------------------------------------

def play_bgm(path: str, *, volume: float = 1.0, loop: bool = True) -> None:
    """播放背景音乐。"""

def stop_bgm() -> None:
    """停止背景音乐。"""

def play_sfx(path: str, *, volume: float = 1.0) -> None:
    """播放音效。"""

def set_volume(vol: float) -> None:
    """设置主音量 (0.0..1.0)。"""

def stop_audio() -> None:
    """停止所有音频。"""

# ---------------------------------------------------------------------------
# 计时 / 屏幕特效（交互指令，需 yield）
# ---------------------------------------------------------------------------

def wait(secs: float) -> Interaction:
    """等待 N 秒后自动继续。"""

def fade_out(*, duration: float = 0.5, r: float = 0.0, g: float = 0.0, b: float = 0.0) -> Interaction:
    """淡出到指定颜色 (0..1)。"""

def fade_in(*, duration: float = 0.5) -> Interaction:
    """从黑色淡入。"""

def shake(*, duration: float = 0.3, intensity: float = 5.0) -> Interaction:
    """屏幕震动。intensity 越大抖动越剧烈。"""

def transition(kind: str, duration: float = 0.5) -> Interaction:
    """场景转场 (如 "crossfade" / "fade_to_black")。"""

# ---------------------------------------------------------------------------
# 实用工具
# ---------------------------------------------------------------------------

def set_text_speed(cps: float) -> None:
    """设置打字机速度 (字符/秒，0 = 瞬时显示)。"""

def random_int(lo: int = 0, hi: int = 100) -> int:
    """返回 [lo, hi] 区间内的随机整数。"""

def random_float(lo: float = 0.0, hi: float = 1.0) -> float:
    """返回 [lo, hi] 区间内的随机浮点数。"""

def log(msg: str) -> None:
    """向引擎日志输出一行调试信息。"""

# ---------------------------------------------------------------------------
# 增强 API (Phase 7)
# ---------------------------------------------------------------------------

def set_font(path: str, size: float = 26.0) -> None:
    """运行时切换字体 (文件名或路径, 像素大小)。"""

def set_window_title(title: str) -> None:
    """设置窗口标题。"""

def set_background_color(r: float, g: float, b: float) -> None:
    """设置背景清除色 (0..1)。"""

def get_window_size() -> Tuple[int, int]:
    """返回 (width, height)。"""

def set_auto_advance(ms: int) -> None:
    """设置自动推进延迟 (毫秒，0 = 关闭)。"""

def screenshot(path: str) -> None:
    """将当前画面保存到指定路径。"""

def get_script_path() -> str:
    """返回当前脚本文件的绝对路径。"""
