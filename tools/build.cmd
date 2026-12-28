@echo off
setlocal
set VSLANG=1033
cd /d "%~dp0.."
if not defined VSCMD_VER (
    for /f "tokens=*" %%i in ('"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set "VSROOT=%%i"
)
if not defined VSCMD_VER call "%VSROOT%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 -no_logo || exit /b 1
rem Keep the localized /showIncludes prefix identical for CMake and Ninja.
for /f "tokens=2 delims=:" %%p in ('chcp') do set "OLD_CP=%%p"
chcp 65001 >nul
call :build %*
set "RESULT=%ERRORLEVEL%"
if defined OLD_CP chcp %OLD_CP% >nul
exit /b %RESULT%

:build
set "BUILD_DIR=build-sprig-ninja"
cmake -S . -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_DISABLE_FIND_PACKAGE_Python3=TRUE -DSPRIG_WINDOW_TEST=OFF -DSPRIG_ENABLE_LOGGING=OFF %* || exit /b 1
cmake --build "%BUILD_DIR%" --parallel 5 || exit /b 1
ctest --test-dir "%BUILD_DIR%" --output-on-failure || exit /b 1
cmake --install "%BUILD_DIR%" --prefix dist
exit /b %ERRORLEVEL%
