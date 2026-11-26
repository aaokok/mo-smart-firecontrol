@echo off
setlocal enabledelayedexpansion

set "ROOT=%~dp0.."
for %%I in ("%ROOT%") do set "ROOT=%%~fI"
set "BUILD_DIR=%ROOT%\build\x86-release"

REM Locate Visual Studio (prefer vswhere, fallback to verified local VS 2026 path)
set "VS_INSTALL="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%I in (`"%VSWHERE%" -all -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        set "VS_INSTALL=%%I"
    )
)
if not defined VS_INSTALL (
    if exist "E:\Microsoft Visual Studio\Community\VC\Auxiliary\Build\vcvarsall.bat" (
        set "VS_INSTALL=E:\Microsoft Visual Studio\Community"
    )
)
if not defined VS_INSTALL (
    echo [ERROR] Could not locate Visual Studio with C++ x86 tools.
    exit /b 1
)

echo [BUILD] Initializing MSVC x86 toolchain from: "%VS_INSTALL%"
call "%VS_INSTALL%\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul
if errorlevel 1 (
    echo [ERROR] Failed to initialize vcvarsall.bat x86
    exit /b 1
)

echo [BUILD] Configuring CMake (Ninja, x86, Release)...
cmake -S "%ROOT%" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 (
    echo [ERROR] CMake configure failed.
    exit /b 1
)

echo [BUILD] Building SmartFireControl.dll...
cmake --build "%BUILD_DIR%"
if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b 1
)

set "DLL_PATH=%BUILD_DIR%\SmartFireControl.dll"
if not exist "%DLL_PATH%" (
    echo [ERROR] Output DLL not found: "%DLL_PATH%"
    exit /b 1
)

echo.
echo [VERIFY] Running four-way hook collision and .syhks00 verifier...
python "%ROOT%\tools\check_ares_hooks.py" --verify-dll "%DLL_PATH%"
if errorlevel 1 (
    echo [ERROR] Post-build DLL verification FAILED!
    exit /b 1
)

echo.
echo [SUCCESS] Built and verified: "%DLL_PATH%"
exit /b 0
