@echo off
rem Burnout Dominator Reversed - the launcher. Launcher.pyw opens it without this console window; this file is for
rem a PC where double-clicking a .pyw file does nothing, and says what to install when there is no Python.
setlocal
cd /d "%~dp0"
where pyw >nul 2>nul && (start "" pyw -3 tools\launcher.py & exit /b)
where pythonw >nul 2>nul && (start "" pythonw tools\launcher.py & exit /b)
echo Python was not found. Install it with:  winget install Python.Python.3.12
echo.
pause
