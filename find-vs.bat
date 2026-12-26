@echo off
rem Opens the Visual Studio C++ environment, whichever edition is installed.
set "VSROOT="
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if "%VSROOT%"=="" echo Visual Studio 2022 with "Desktop development with C++" was not found.& exit /b 1
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
