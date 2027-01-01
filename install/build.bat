@echo off
setlocal
cd /d "%~dp0\.."

if not defined PYTHON set "PYTHON=python"
"%PYTHON%" install\package.py
if errorlevel 1 exit /b %errorlevel%

echo.
echo Lunar package assets: install\build\
