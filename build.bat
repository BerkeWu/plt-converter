@echo off
chcp 65001 >nul
cd /d %~dp0
py -3 -m venv .venv || goto :err
.venv\Scripts\pip install -r requirements.txt pyinstaller || goto :err
.venv\Scripts\pyinstaller --noconfirm --windowed --name PatternMarkerCut run.py || goto :err
echo.
echo 已生成 dist\PatternMarkerCut\PatternMarkerCut.exe（整个文件夹一起拷贝使用）
pause
exit /b 0
:err
echo 打包失败，请把上面的错误信息发给开发者
pause
exit /b 1
