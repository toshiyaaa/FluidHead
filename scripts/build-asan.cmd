@echo off
rem Build with memory error checks (AddressSanitizer) into build-asan, for fluidhead_ui_tests.
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
chcp 65001 >nul
if "%QT_ROOT%"=="" set "QT_ROOT=C:\Qt-oss\6.8.3\msvc2022_64"
cd /d "%~dp0.." || exit /b 1
rem Configured every time, see build.cmd.
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Release -DFLUIDHEAD_ASAN=ON -DCMAKE_PREFIX_PATH="%QT_ROOT%" >nul || exit /b 1
cmake --build build-asan --parallel 8 || exit /b 1
rem The sanitizer's DLL next to the programs.
copy /y "%VCToolsInstallDir%bin\Hostx64\x64\clang_rt.asan_dynamic-x86_64.dll" build-asan >nul
