@echo off
setlocal

rem Windows build using the MSYS2 UCRT64 toolchain (g++ / Qt5 / bzip2 / lz4 / cmake / ninja).
rem If MSYS2 is not installed in C:\msys64, set MSYS2_ROOT first: set MSYS2_ROOT=D:\msys64

if "%MSYS2_ROOT%"=="" set "MSYS2_ROOT=C:\msys64"
set "TOOLCHAIN=%MSYS2_ROOT%\ucrt64"
set "PROJECT_DIR=%~dp0."
set "BUILD_DIR=%~dp0build"

if not exist "%TOOLCHAIN%\bin\g++.exe" (
  echo MSYS2 toolchain not found: %TOOLCHAIN%
  echo Install MSYS2 to C:\msys64, or set MSYS2_ROOT to its install directory.
  exit /b 1
)

rem Put the toolchain first so MSVC / other MinGW installs on PATH are ignored.
set "PATH=%TOOLCHAIN%\bin;%PATH%"
set "CMAKE_PREFIX_PATH=%TOOLCHAIN%"

echo ============================================
echo   Bag Parser - Build (C++ / Qt5 / MinGW)
echo ============================================
echo.

rem A build dir configured by another generator (e.g. NMake) makes CMake fail; drop stale cache.
if exist "%BUILD_DIR%\CMakeCache.txt" (
  findstr /C:"CMAKE_GENERATOR:INTERNAL=Ninja" "%BUILD_DIR%\CMakeCache.txt" >nul 2>nul || (
    echo Removing stale build cache in %BUILD_DIR% ...
    rmdir /s /q "%BUILD_DIR%"
  )
)

echo [1/3] CMake configure ...
cmake -S "%PROJECT_DIR%" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="%TOOLCHAIN%"
if errorlevel 1 (
  echo CMake configure failed
  exit /b 1
)

echo [2/3] Build ...
cmake --build "%BUILD_DIR%"
if errorlevel 1 (
  echo Build failed
  exit /b 1
)

echo [3/3] Deploy runtime ...
rem Qt DLLs and plugins are handled by windeployqt; MSYS2 Qt has no ANGLE / software GL, skip those.
"%TOOLCHAIN%\bin\windeployqt-qt5.exe" --release --no-translations --compiler-runtime --no-angle --no-opengl-sw "%BUILD_DIR%\bag_gui.exe"
if errorlevel 1 (
  echo Qt runtime deployment failed
  exit /b 1
)

rem windeployqt does not copy third-party libs that Qt5Gui depends on
rem (bzip2 / harfbuzz / icu / freetype ...). Copy them explicitly;
rem if MSYS2 upgrades Qt and renames one of these, refresh this list.
for %%D in (
  liblz4.dll libbz2-1.dll
  libdouble-conversion.dll libicudt78.dll libicuin78.dll libicuuc78.dll
  libpcre2-16-0.dll libpcre2-8-0.dll libz-1.dll zlib1.dll libzstd.dll
  libmd4c.dll libharfbuzz-0.dll libpng16-16.dll libfreetype-6.dll
  libglib-2.0-0.dll libgraphite2.dll
  libbrotlidec.dll libbrotlicommon.dll libintl-8.dll libiconv-2.dll
) do if not exist "%BUILD_DIR%\%%D" copy /y "%TOOLCHAIN%\bin\%%D" "%BUILD_DIR%\" >nul

echo.
echo Done: %BUILD_DIR%\bag_gui.exe
