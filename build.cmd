@echo off
rem Build the film renderer. Single translation unit, no third-party dependencies.
setlocal
set HERE=%~dp0
cd /d "%HERE%."
if not exist obj mkdir obj

where cl >nul 2>nul
if errorlevel 1 (
    call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 -no_logo
)
cl /nologo /O2 /Oi /GS- /EHsc /arch:AVX2 /std:c++17 film.cpp /Fe:film.exe /Fo:obj\
if errorlevel 1 exit /b 1
echo BUILD_OK film.exe
