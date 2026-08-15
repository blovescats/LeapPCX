@echo off
REM LeapPCX build script
REM Run this from any directory — it uses %~dp0 to locate the source root.
REM -----------------------------------------------------------------------
REM If you installed Qt 5.6.2 to a different path, change QT_ROOT here:
set QT_ROOT=C:\Qt\Qt5.6.2
REM -----------------------------------------------------------------------

REM Change to the directory where this .bat lives (the source root),
REM regardless of where the command prompt was when you ran it.
cd /d "%~dp0"

set QT_MINGW=%QT_ROOT%\Tools\mingw492_32\bin
set QT_BIN=%QT_ROOT%\5.6\mingw49_32\bin

REM Prepend Qt's MinGW and Qt's own bin to PATH for this session only.
REM Nothing is changed permanently; your system PATH is untouched.
set PATH=%QT_MINGW%;%QT_BIN%;%PATH%

REM Create and enter the build directory
if not exist build mkdir build
cd build

REM Configure with CMake.
REM CMAKE_PREFIX_PATH tells CMake where Qt's CMake config files are.
cmake .. ^
    -G "MinGW Makefiles" ^
    -DCMAKE_C_COMPILER=gcc ^
    -DCMAKE_CXX_COMPILER=g++ ^
    -DCMAKE_PREFIX_PATH=%QT_ROOT%\5.6\mingw49_32 ^
    -DCMAKE_BUILD_TYPE=Release

if errorlevel 1 (
    echo.
    echo CMake configuration FAILED. See errors above.
    pause
    exit /b 1
)

REM Build
taskkill /im "LeapPCX.exe"
mingw32-make

if errorlevel 1 (
    echo.
    echo Build FAILED. See errors above.
    pause
    exit /b 1
)

REM Copy the Qt DLLs LeapPCX needs next to the .exe so it runs standalone.
"%QT_BIN%\windeployqt.exe" --release LeapPCX.exe

echo.
echo Build complete, press any key to start LeapPCX...
pause >nul
LeapPCX.exe