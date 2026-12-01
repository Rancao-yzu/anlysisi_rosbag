@echo off
chcp 65001 >nul
setlocal

rem 需要 CMake、Qt5（如 C:\Qt\5.15.2\msvc2019_64）以及 bz2 / lz4 依赖。
rem 如果 CMake 找不到 Qt5，先设置环境变量：set CMAKE_PREFIX_PATH=C:\Qt\5.15.2\msvc2019_64

set "PROJECT_DIR=%~dp0."
set "BUILD_DIR=%~dp0build"

echo ============================================
echo   Bag Parser - Build (C++ / Qt5)
echo ============================================
echo.

echo [1/2] CMake 配置 ...
cmake -S "%PROJECT_DIR%" -B "%BUILD_DIR%" -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 (
  echo CMake 配置失败
  exit /b 1
)

echo [2/2] 编译 ...
cmake --build "%BUILD_DIR%" --config Release
if errorlevel 1 (
  echo 编译失败
  exit /b 1
)

echo.
echo 完成: %BUILD_DIR%\Release\bag_gui.exe（单配置生成器在 %BUILD_DIR%\bag_gui.exe）
