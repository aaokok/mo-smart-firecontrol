@echo off
setlocal enabledelayedexpansion

set "ROOT=%~dp0.."
for %%I in ("%ROOT%") do set "ROOT=%%~fI"
set "BUILD_DIR=%ROOT%\build\x86-release"
set "RELEASE_DEBUG_DIR=%ROOT%\build\release\debug"
set "RELEASE_AUTO_DIR=%ROOT%\build\release\auto"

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

echo [BUILD] Building SmartFireControl (Debug + Auto editions) and sfc_sim...
cmake --build "%BUILD_DIR%"
if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b 1
)

set "DLL_DEBUG=%BUILD_DIR%\SmartFireControl.dll"
set "DLL_AUTO=%BUILD_DIR%\SmartFireControl_Auto.dll"
if not exist "%DLL_DEBUG%" (
    echo [ERROR] Output DLL not found: "%DLL_DEBUG%"
    exit /b 1
)
if not exist "%DLL_AUTO%" (
    echo [ERROR] Output DLL not found: "%DLL_AUTO%"
    exit /b 1
)

echo.
echo [VERIFY] Running four-way hook collision check on Debug Edition...
python "%ROOT%\tools\checks\check_ares_hooks.py" --verify-dll "%DLL_DEBUG%"
if errorlevel 1 (
    echo [ERROR] Post-build Debug DLL verification FAILED!
    exit /b 1
)

echo.
echo [VERIFY] Running four-way hook collision check on Auto Clean Edition...
python "%ROOT%\tools\checks\check_ares_hooks.py" --verify-dll "%DLL_AUTO%"
if errorlevel 1 (
    echo [ERROR] Post-build Auto DLL verification FAILED!
    exit /b 1
)

REM Stage clean drop-in distribution folders (both named SmartFireControl.dll to prevent Syringe dual-load)
if not exist "%RELEASE_DEBUG_DIR%" mkdir "%RELEASE_DEBUG_DIR%"
if not exist "%RELEASE_AUTO_DIR%" mkdir "%RELEASE_AUTO_DIR%"
copy /Y "%DLL_DEBUG%" "%RELEASE_DEBUG_DIR%\SmartFireControl.dll" >nul
copy /Y "%DLL_AUTO%" "%RELEASE_AUTO_DIR%\SmartFireControl.dll" >nul

echo.
echo [SUCCESS] Built, verified and staged both editions:
echo   Debug Edition : "%RELEASE_DEBUG_DIR%\SmartFireControl.dll"
echo   Auto Edition  : "%RELEASE_AUTO_DIR%\SmartFireControl.dll"
exit /b 0
