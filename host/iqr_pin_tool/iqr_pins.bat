@echo off
chcp 65001 >nul
cd /d "%~dp0"
where py >nul 2>&1
if %ERRORLEVEL%==0 (
  py -3 "%~dp0iqr_pins.py" %*
  goto :eof
)
where python >nul 2>&1
if %ERRORLEVEL%==0 (
  python "%~dp0iqr_pins.py" %*
  goto :eof
)
echo Python 3 not found. Please install Python 3 with pyserial and tkinter.
exit /b 1
