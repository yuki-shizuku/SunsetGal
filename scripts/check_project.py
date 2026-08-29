#!/usr/bin/env python3
# scripts/check_project.py — `sunset-gal check <project_dir>` 的静态校验器。
#
# 三项检查（只读，绝不执行作者代码）：
#   1. 结构  : sg_project.json 存在且为合法 JSON，window/keys/auto_advance/
#              font_size/ui_strings/slot_bg_color 等字段类型正确；
#   2. 语法  : script/ 与 ui/ 下所有 .py 可编译（py_compile）；
#   3. 引用  : 扫描 .py 里 sg.background/show/play_bgm/play_sfx/voice(...) 的
#              资源路径参数，确认 assets/（loose）下存在。
#
# 用法: python check_project.py <project_dir>
# 退出码: 0 = 全部通过, 1 = 存在 error（warning 不阻断）。

import ast
import json
import re
import sys
from pathlib import Path

# sg.* 中第一个字符串参数为资源路径的调用（路径 → 资源类型说明）。
_REF_PATTERN = re.compile(
    r"""sg\.(background|show|play_bgm|play_sfx|voice|play_voice)
        \s*\(\s*["']([^"']+)["']""",
    re.VERBOSE,
)

errors: list[str] = []
warnings: list[str] = []


def error(msg: str) -> None:
    errors.append(msg)
    print(f"  [ERROR] {msg}")


def warning(msg: str) -> None:
    warnings.append(msg)
    print(f"  [WARN ] {msg}")


# --- 1. manifest 结构 -------------------------------------------------------
def check_manifest(project: Path) -> None:
    mf = project / "sg_project.json"
    if not mf.exists():
        error(f"缺少 sg_project.json（{mf}）——引擎无法读取项目配置")
        return
    try:
        data = json.loads(mf.read_text(encoding="utf-8-sig"))
    except Exception as e:  # noqa: BLE001
        error(f"sg_project.json 不是合法 JSON: {e}")
        return
    if not isinstance(data, dict):
        error("sg_project.json 顶层必须是对象")
        return

    def check_field(name: str, types: tuple, hint: str) -> None:
        if name not in data:
            return  # 可选字段，缺省用引擎默认
        if not isinstance(data[name], types):
            error(f"sg_project.json '{name}' 类型错误（应为 {hint}）")

    check_field("window", (dict,), "对象 {title,width,height,vsync,bg_color}")
    check_field("keys", (dict,), "对象（键位绑定表）")
    check_field("ui_strings", (dict,), "对象（UI 文案覆盖）")
    check_field("auto_advance", (int, float), "数字（秒/行，0=关闭）")
    check_field("font_size", (int,), "整数")
    check_field("slot_bg_color", (str,), "字符串（hex 颜色）")
    check_field("slot_bg_image", (str,), "字符串（图片路径）")

    win = data.get("window")
    if isinstance(win, dict):
        if "title" in win and not isinstance(win["title"], str):
            error("window.title 应为字符串")
        if "width" in win and not isinstance(win["width"], int):
            error("window.width 应为整数")
        if "height" in win and not isinstance(win["height"], int):
            error("window.height 应为整数")
        if "vsync" in win and not isinstance(win["vsync"], bool):
            error("window.vsync 应为布尔")
        if "bg_color" in win and not isinstance(win["bg_color"], str):
            error("window.bg_color 应为字符串（hex）")

    keys = data.get("keys")
    if isinstance(keys, dict):
        for k, v in keys.items():
            ok = isinstance(v, str) or (
                isinstance(v, list) and all(isinstance(x, str) for x in v)
            )
            if not ok:
                error(f"keys.{k} 应为字符串或字符串数组（空串=解绑）")


# --- 2. Python 语法 --------------------------------------------------------
def check_py_syntax(project: Path) -> None:
    for py in sorted(project.glob("script/**/*.py")) + sorted(
        project.glob("ui/**/*.py")
    ):
        try:
            ast.parse(py.read_text(encoding="utf-8-sig"), filename=str(py))
        except SyntaxError as e:
            error(f"{py.relative_to(project)} 语法错误: 第 {e.lineno} 行 {e.msg}")


# --- 3. 资源引用 -----------------------------------------------------------
def check_asset_refs(project: Path) -> None:
    # 收集 assets/ 下所有 loose 文件（相对路径，正斜杠）。
    loose: set[str] = set()
    if (project / "assets").is_dir():
        for f in (project / "assets").rglob("*"):
            if f.is_file():
                loose.add(f.relative_to(project).as_posix())

    if not loose:
        warning("assets/ 目录为空或不存在——资源引用检查跳过")

    for py in sorted(project.glob("script/**/*.py")) + sorted(
        project.glob("ui/**/*.py")
    ):
        try:
            src = py.read_text(encoding="utf-8-sig")
        except OSError:
            continue
        for m in _REF_PATTERN.finditer(src):
            kind, path = m.group(1), m.group(2)
            if not path or "{" in path or path.startswith("$"):
                continue  # 模板占位 / 动态路径，跳过
            candidates = {path}
            if not path.startswith("assets/"):
                candidates.add("assets/" + path)
            if not any(c in loose for c in candidates):
                rel = py.relative_to(project)
                error(f"{rel}: {kind} 引用 '{path}' 在 assets/ 下不存在")


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    project = Path(sys.argv[1]).resolve()
    if not project.is_dir():
        print(f"[ERROR] 不是项目目录: {project}", file=sys.stderr)
        return 1

    print(f"== 检查 {project} ==")
    check_manifest(project)
    check_py_syntax(project)
    check_asset_refs(project)

    print(f"== 结果: {len(errors)} error(s), {len(warnings)} warning(s) ==")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
