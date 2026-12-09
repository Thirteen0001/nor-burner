@echo off
rem Build a single-file Windows executable: dist\BurnerHost.exe
setlocal
cd /d "%~dp0"
python -m pip install -r requirements-dev.txt || exit /b 1
python -m PyInstaller --noconfirm --clean --onefile --windowed --hidden-import serial.tools.list_ports_windows --name BurnerHost burner_host.py || exit /b 1
echo.
echo Done: dist\BurnerHost.exe
