@echo off
call "%~dp0find-vs.bat" || exit /b 1
if not exist "%~dp0build" mkdir "%~dp0build"
cd /d "%~dp0build"
cl /nologo /std:c++20 /O2 /EHsc /W4 /MT /DUNICODE /D_UNICODE /DNOMINMAX ..\tests\test.cpp ..\src\engine.cpp /Fe:test.exe /link ole32.lib avrt.lib mfplat.lib mfreadwrite.lib mfuuid.lib propsys.lib user32.lib
