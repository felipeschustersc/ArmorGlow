@echo off
rem Builds ArmorGlow.dll (32-bit) with zig cc.
rem Usage: build.bat [client system folder]   - the DLL and ArmorGlow.ini are copied there when given.
rem Needs: zig (https://ziglang.org) and Python 3 (shaders are compiled with the Windows d3dcompiler_47.dll).
rem Set ZIG to the full path of zig.exe if it is not in the PATH.
if "%ZIG%"=="" set ZIG=zig
set CLIENT=%~1

cd /d "%~dp0"
echo [1/3] Compiling shaders...
py -3 tools\mk_shaders.py || goto :fail

echo [2/3] Compiling ArmorGlow.dll...
%ZIG% cc -target x86-windows-gnu -O2 -shared -Iminhook\include -o ArmorGlow.dll src\main.c src\glow.c minhook\buffer.c minhook\hook.c minhook\trampoline.c minhook\hde\hde32.c || goto :fail

if "%CLIENT%"=="" goto :done
echo [3/3] Copying to %CLIENT%...
copy /y ArmorGlow.dll "%CLIENT%\ArmorGlow.dll" || goto :fail
if not exist "%CLIENT%\ArmorGlow.ini" copy /y ArmorGlow.ini "%CLIENT%\ArmorGlow.ini"

:done
echo [OK] ArmorGlow.dll built.
exit /b 0

:fail
echo [ERROR] Build failed.
exit /b 1
