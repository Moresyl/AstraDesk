@echo off
rem AstraDesk build helper (MSVC Build Tools + CMake + Ninja).
rem Usage: tools\build.cmd [Debug|Release] [extra cmake args...]
setlocal
if not defined BUILD_TOOLS set "BUILD_TOOLS=%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools"
if not exist "%BUILD_TOOLS%\VC\Auxiliary\Build\vcvarsall.bat" if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" (
    for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "BUILD_TOOLS=%%i"
)
if not exist "%BUILD_TOOLS%\VC\Auxiliary\Build\vcvarsall.bat" (
    echo vcvarsall.bat not found under %BUILD_TOOLS%
    exit /b 1
)
call "%BUILD_TOOLS%\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul
if errorlevel 1 exit /b 1
set "VSLANG=1033"
set "CMAKE=%BUILD_TOOLS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA=%BUILD_TOOLS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
set "PATH=%NINJA%;%PATH%"
set "CONFIG=%~1"
if "%CONFIG%"=="" set "CONFIG=Release"
if /i not "%CONFIG%"=="Debug" if /i not "%CONFIG%"=="Release" (
    echo Usage: tools\build.cmd [Debug^|Release] [extra CMake arguments]
    exit /b 2
)
if not defined ASTRADESK_BUILD_DIR set "ASTRADESK_BUILD_DIR=%~dp0..\build"
rem SHIFT treats '=' as a separator. Keep the original tail intact for -Dkey=value.
set "EXTRA="
for /f "tokens=1,*" %%i in ("%*") do set "EXTRA=%%j"
"%CMAKE%" -G Ninja -B "%ASTRADESK_BUILD_DIR%" -S "%~dp0.." -DCMAKE_BUILD_TYPE=%CONFIG% -DASTRADESK_ASAN=OFF -DASTRADESK_WERROR=OFF %EXTRA% || exit /b 1
if defined ASTRADESK_BUILD_TARGET (
    "%CMAKE%" --build "%ASTRADESK_BUILD_DIR%" --target "%ASTRADESK_BUILD_TARGET%" || exit /b 1
) else (
    "%CMAKE%" --build "%ASTRADESK_BUILD_DIR%" || exit /b 1
)
endlocal
