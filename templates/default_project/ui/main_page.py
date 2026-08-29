# ui/main_page.py — 用真正的 Python 定义主页面（优先于同目录的 main_page.json）。
#
# 引擎内嵌 CPython 3.10。本文件被执行时，sg_main 模块已注入命名空间，可用
# 声明式 API 定义标题、背景与按钮。按钮的 on_click 可以是任意 Python 函数；
# 其返回值（字符串）决定点击后的行为：
#   "start" / "quit" / "settings" / "load" / "continue"  -> 触发内置动作
#   返回 "" 或 None                                    -> 留在主页面（执行自定义逻辑）
# 你也可以在 on_click 里写任意 Python：日志、读写文件、调用 sg.* 等。
#
# 与 main_page.json 的关系：两者只需存在一个。若 main_page.py 存在则优先使用，
# 否则回退到 main_page.json。删掉其中一个即可切换配置方式。

import sg_main

# ---- 标题（文字 或 PNG 图片，图片优先）-----------------------------------
sg_main.set_title("My Visual Novel", color="1.0,0.86,0.55")
# sg_main.set_title_image("assets/ui/title.png")

# ---- 背景（图片 或 纯色兜底）---------------------------------------------
sg_main.set_background("assets/bg/BG.jpg", color="0.02,0.03,0.06")

# ---- 饱和度控制（单字节有符号整数，默认 0）--------------------------------
#   set_grayscale(v):  v < 0 去饱和（越负越灰，最小 -128 = 纯灰）
#                      v = 0 素材原本色调（不变）
#                      v > 0 加饱和（越正越艳，最大 +127 ≈ 2× 饱和）
sg_main.set_grayscale(0)


# ---- 按钮点击回调（真实 Python 函数）-------------------------------------
def on_start():
    # 在这里写任意 Python：加载存档、初始化状态、调用 sg.* 等。
    sg_main.log("玩家点击了「开始游戏」")
    return "start"          # 内置：开始新游戏（淡出后进入剧本）


# ---- 注册按钮 -------------------------------------------------------------
sg_main.button("开始游戏", on_click=on_start)   # on_click 返回 "start"
sg_main.button("继续游戏", action="continue")   # 内置：读取最近的存档继续
sg_main.button("设置",     action="settings")    # 内置：打开设置
sg_main.button("读档",     action="load")        # 内置：打开读档
sg_main.button("退出",     action="quit")        # 内置：退出游戏
