# SunsetGal 默认项目 — 剧本入口 (authoring template).
#
# 你写的就是真正的 Python 文件。引擎内嵌 CPython 3.10，并通过注入的 `sg`
# 模块提供视觉小说指令。核心语法：定义一个生成器 `main()`，每次
# `yield sg.<交互指令>(...)` 都会把剧本暂停，等玩家推进后从 yield 处继续。
#
# 交互指令 (必须 yield): sg.say / sg.menu / sg.wait / sg.fade_out /
#   sg.fade_in / sg.shake / sg.transition / sg.end
# 立即指令 (不要 yield):  sg.background / sg.show / sg.play_bgm / sg.set_* …
#
# 资源路径相对于项目根目录 (assets/...)。缺失资源会回退为程序化纹理，
# 所以本文件即使在没有美术资源时也能直接跑。

def main():
    # ---- 场景与立绘 (立即生效) ------------------------------------------
    sg.log("剧本启动")
    sg.background("assets/bg/intro.png")
    sg.show("assets/character/hero.png", x=0.06, h=0.72)

    # 窗口标题与背景色可在运行时设置
    sg.set_window_title("我的视觉小说 - my_novel")
    sg.set_background_color(0.02, 0.03, 0.06)

    # ---- 对话 (yield 暂停) ----------------------------------------------
    yield sg.say("旁白", "欢迎来到你的视觉小说。")
    yield sg.say("旁白", "编辑 script/main.py 即可开始你的故事。")
    yield sg.say("旁白", "把美术资源放进 assets/bg 与 assets/character。")

    # ---- 运行时切换字体 (Phase 7) ---------------------------------------
    sg.set_font("NaiLaoTi.ttf", 26)
    yield sg.say("旁白", "字体已切换为 NaiLaoTi.ttf，支持中文显示。")

    # ---- 自动推进演示 (Phase 7) -----------------------------------------
    sg.set_auto_advance(3000)
    yield sg.say("旁白", "自动推进模式已开启（每 3 秒自动继续）...")
    yield sg.say("旁白", "自动推进演示")
    sg.set_auto_advance(0)
    yield sg.say("旁白", "自动推进已关闭")

    # ---- 选项菜单：yield 返回玩家所选下标 ------------------------------
    choice = yield sg.menu("接下来？", ["继续", "制作人员"])

    if choice == 0:
        yield sg.say("旁白", "TODO: 在这里写第一章。")
    else:
        yield sg.say("旁白", "由 SunsetGal 引擎制作。")
        yield sg.say("旁白", "引擎版本 0.2.0 — 嵌入式 Python 剧本")

    # ---- 屏幕特效 (yield) -----------------------------------------------
    yield sg.fade_out(duration=0.6, r=0.0, g=0.0, b=0.05)
    yield sg.fade_in(duration=0.6)

    # 结束剧本
    sg.end()
