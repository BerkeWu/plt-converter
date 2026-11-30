@echo off
chcp 65001 >nul
cd /d %~dp0
echo [1/4] 检查 Python...
py -3 --version >nul 2>&1
if errorlevel 1 (
  echo 未找到 Python，尝试用 winget 自动安装 Python 3.12...
  winget install -e --id Python.Python.3.12 --accept-package-agreements --accept-source-agreements
  if errorlevel 1 (
    echo 自动安装失败。请手动安装 Python 3.10 以上版本（python.org，勾选 Add to PATH），然后重新运行本文件。
    pause & exit /b 1
  )
  echo Python 已安装。请关闭本窗口，再双击一次 install.bat 继续。
  pause & exit /b 0
)
echo [2/4] 创建运行环境...
if not exist .venv py -3 -m venv .venv || goto :err
echo [3/4] 安装依赖（需要联网，约 300MB）...
.venv\Scripts\python -m pip install --upgrade pip >nul
.venv\Scripts\pip install -r requirements.txt || goto :err
echo [4/4] 创建桌面快捷方式...
powershell -NoProfile -Command "$s=(New-Object -ComObject WScript.Shell).CreateShortcut([Environment]::GetFolderPath('Desktop')+'\纸样排版切割.lnk');$s.TargetPath='%~dp0.venv\Scripts\pythonw.exe';$s.Arguments='run.py';$s.WorkingDirectory='%~dp0';$s.Save()"
echo.
echo 安装完成。双击桌面“纸样排版切割”即可使用。
pause
exit /b 0
:err
echo 安装失败，请把上面的错误信息发给开发者。
pause
exit /b 1
