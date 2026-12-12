@echo off
rem Launch the development build of FluidHead with Qt's DLLs on PATH.
rem Without arguments it opens the sample preset.
set "ROOT=%~dp0.."
set "PATH=C:\Qt-oss\6.8.3\msvc2022_64\bin;%PATH%"
if "%~1"=="" (
  start "" "%ROOT%\build\FluidHead.exe" "%ROOT%\samples\demo.fluidhead"
) else (
  start "" "%ROOT%\build\FluidHead.exe" %*
)
