@echo off
rem FluidHead local build (Release). Usage: scripts\build.cmd
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
rem UTF-8 console so the Japanese cl's /showIncludes matches ninja's deps prefix.
chcp 65001 >nul

if "%QT_ROOT%"=="" set "QT_ROOT=C:\Qt-oss\6.8.3\msvc2022_64"
set "SRC=%~dp0.."
cd /d "%SRC%" || exit /b 1
if not exist build\build.ninja (
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="%QT_ROOT%" || exit /b 1
)
cmake --build build --parallel 8 || exit /b 1
