@echo off
REM Build Second Wind LAA Launcher for Dragon Age: Origins
REM Requires Visual Studio 2022 with C/C++ workload
setlocal

set VS_PATH=C:\Program Files\Microsoft Visual Studio\2022\Community
call "%VS_PATH%\VC\Auxiliary\Build\vcvarsall.bat" x86 > nul 2>&1
if %ERRORLEVEL% NEQ 0 (
    echo ERROR: Visual Studio 2022 not found.
    exit /b 1
)

pushd %~dp0\..
echo Building DAO-4GB-Patch.exe (32-bit)...
cl.exe /O2 /W3 /Fe:build\DAO-4GB-Patch.exe src\laa_launcher.c ntdll.lib advapi32.lib comctl32.lib user32.lib gdi32.lib shell32.lib /link /SUBSYSTEM:WINDOWS
if %ERRORLEVEL% EQU 0 (
    echo Build succeeded: build\DAO-4GB-Patch.exe
    del laa_launcher.obj 2>nul
) else (
    echo Build FAILED.
    exit /b 1
)
popd
