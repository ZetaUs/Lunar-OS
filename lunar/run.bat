@echo off
setlocal

cd /d "%~dp0"

set GCC="%~dp0\..\Program\MinGW64\bin\gcc.exe"

echo === 1/3 Build kernel ===
python tools\gen_cursor.py
if errorlevel 1 goto fail
python build.py
if errorlevel 1 goto fail

echo.
echo === 2/3 Build preview ===
"%GCC%" -O2 _preview\sim.c -o _preview\sim.exe
if errorlevel 1 goto fail

echo.
echo === 3/3 Export screenshots ===
pushd _preview
sim.exe load
sim.exe login
sim.exe move
sim.exe ibeam
sim.exe hand
python to_png.py out_load.bin  out_load.png
python to_png.py out_login.bin out_login.png
python to_png.py out_move.bin  out_move.png
python to_png.py out_ibeam.bin out_ibeam.png
python to_png.py out_hand.bin  out_hand.png
popd

echo.
echo === Done ===
echo   Output:  build\lunar.elf
echo   Preview: _preview\out_load.png
echo             _preview\out_login.png
echo             _preview\out_move.png
echo             _preview\out_ibeam.png
echo             _preview\out_hand.png
exit /b 0

:fail
echo.
echo *** FAILED, see errors above ***
exit /b 1