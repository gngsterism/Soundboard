@echo off
rem Builds Soundboard.exe next to this file.
call "%~dp0find-vs.bat" || exit /b 1
if "%OUT%"=="" set OUT=Soundboard.exe
if not exist "%~dp0build\app" mkdir "%~dp0build\app"
cd /d "%~dp0build\app"
rc /nologo /fo app.res ..\..\src\app.rc || exit /b 1
cl /nologo /std:c++20 /O2 /GL /Gy /EHsc /W4 /MP /MT /guard:cf /DUNICODE /D_UNICODE /DNOMINMAX ..\..\src\main.cpp ..\..\src\engine.cpp app.res /Fe:..\..\%OUT% /link /SUBSYSTEM:WINDOWS /MANIFEST:NO /LTCG /OPT:REF /OPT:ICF ole32.lib avrt.lib mfplat.lib mfreadwrite.lib mfuuid.lib propsys.lib user32.lib gdi32.lib shell32.lib shlwapi.lib comctl32.lib comdlg32.lib advapi32.lib d2d1.lib dwrite.lib dwmapi.lib
