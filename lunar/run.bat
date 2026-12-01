@echo off
chcp 65001
setlocal

cd /d "%~dp0"

set GCC=D:\NewX\OS\Try 4\Program\MinGW64\bin\gcc.exe

echo === 1/3 构建内核 ===
python tools\gen_cursor.py
if errorlevel 1 goto fail
python build.py
if errorlevel 1 goto fail

echo.
echo === 2/3 编译预览程序 ===
"%GCC%" -O2 _preview\sim.c -o _preview\sim.exe
if errorlevel 1 goto fail

echo.
echo === 3/3 导出界面截图 ===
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
echo === 完成 ===
echo   构建产物: build\lunar.elf
echo   预览图  : _preview\out_load.png
echo             _preview\out_login.png（箭头居中）
echo             _preview\out_move.png（移动后）
echo             _preview\out_ibeam.png（悬停密码框）
echo             _preview\out_hand.png（悬停按钮）
exit /b 0

:fail
echo.
echo *** 失败，请查看上方错误信息 ***
exit /b 1