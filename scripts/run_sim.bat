@echo off
setlocal enabledelayedexpansion

set "ROOT=%~dp0.."
for %%I in ("%ROOT%") do set "ROOT=%%~fI"
set "BUILD_DIR=%ROOT%\build\x86-release"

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

call "%VS_INSTALL%\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul
if errorlevel 1 (
    echo [ERROR] Failed to initialize vcvarsall.bat x86
    exit /b 1
)

cmake -S "%ROOT%" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release >nul
if errorlevel 1 (
    echo [ERROR] CMake configure failed.
    exit /b 1
)

cmake --build "%BUILD_DIR%" --target sfc_sim
if errorlevel 1 (
    echo [ERROR] Build sfc_sim failed.
    exit /b 1
)

echo.
"%BUILD_DIR%\sfc_sim.exe" %*
exit /b %ERRORLEVEL%
