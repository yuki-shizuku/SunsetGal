@echo off
REM ===========================================================================
REM P2 存档管理增强 — 手动验证脚本 (Manual verification for save management)
REM 用法: 双击本文件 (需先已由 sg_build_driver.py run 部署 run.exe 到 demo)
REM ===========================================================================
cd /d "%~dp0..\SunsetGal-code_example"

echo.
echo ================================================================
echo  P2 手动验证 / P2 manual check
echo ================================================================
echo.
echo [场景 A] 覆盖确认 (Overwrite confirm)
echo   1) 在故事界面按 Esc -> 保存游戏
echo   2) 选择一个【已有存档】的槽位, 按 Enter / 空格
echo   3) 应弹出 "覆盖存档 槽 N ?" 对话框, 默认高亮 "取消"
echo      - 按 -> 切到 "确定", 再按 Enter -> 存档被覆盖 (toast: 已保存)
echo      - 按 Esc -> 取消, 不写盘
echo.
echo [场景 B] 删除确认 (Delete confirm, 读档界面)
echo   1) 在故事界面按 Esc -> 读取存档
echo   2) 选择一个【已有存档】的槽位, 按 Delete 键
echo   3) 应弹出 "删除存档 槽 N ?" 对话框
echo      - 选 "确定" -> 槽位 json+缩略图被删除 (toast: 已删除)
echo      - 选 "取消"/Esc -> 不变
echo.
echo [场景 C] 快速存档自动轮换 (Quick-save rotation)
echo   1) 在故事界面连按 10 次 F5 (示例共 9 个槽位)
echo   2) 前 9 次应依次写入 槽1..槽9 (最低空槽优先)
echo   3) 第 10 次应覆写【最旧】的槽 (环形缓冲)
echo   4) 按 F9 应读回【最新】写入的槽 (与 F5 配对)
echo   验证: 检查 save\ 目录下 slot_1..9.json 的修改时间
echo.
echo 现在打开【读档界面】供你验证场景 B (按 Delete 删除):
echo.
start "" "%~dp0..\SunsetGal-code_example\run.exe" --start-mode load --pause 2>nul
echo (若窗口一闪而过, 直接双击 demo 里的 run.exe, 进游戏后走 读取存档 流程)
echo.
pause
