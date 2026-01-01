@echo off
REM Portable build script - can be run from anywhere
REM Requires Visual Studio Build Tools with C++ workload

setlocal
pushd "%~dp0"

where cl >nul 2>&1
if errorlevel 1 (
    echo Error: cl.exe not found. Run from Developer Command Prompt
    echo or run vcvars32.bat first.
    popd
    exit /b 1
)

set BUILD_TYPE=%1
if "%BUILD_TYPE%"=="" set BUILD_TYPE=debug

echo.
if "%BUILD_TYPE%"=="release" (
    echo === Building dinput.dll [RELEASE - no logging] ===
    set EXTRA_FLAGS=/D DINPUT_NO_LOGGING
) else (
    echo === Building dinput.dll [DEBUG - with logging] ===
    set EXTRA_FLAGS=
)

del /f dinput.dll 2>nul

REM Compile version resource
rc /nologo version.rc

cl /nologo /O2 /LD /W3 /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS %EXTRA_FLAGS% dinput_impl.c version.res /Fe:dinput.dll /link /DEF:dinput.def kernel32.lib user32.lib

if exist dinput.dll (
    echo SUCCESS: dinput.dll created
) else (
    echo FAILED: dinput.dll not created
    popd
    exit /b 1
)

echo.
echo Usage: build.bat [debug^|release]
echo Copy dinput.dll to your Ground Control II game folder.
popd
