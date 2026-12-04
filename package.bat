@echo off
setlocal

rem Assemble a ready-to-ship folder from the build output (..\).
rem Run build.bat first, then double-click this script.
rem Result: build\go\bag_parser\  (zip this folder and hand it out)

set "HERE=%~dp0"
set "BUILD_DIR=%HERE%.."
set "OUT=%HERE%bag_parser"

if not exist "%BUILD_DIR%\bag_gui.exe" (
  echo bag_gui.exe not found. Run build.bat first.
  exit /b 1
)

if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%" || goto :fail

copy /y "%BUILD_DIR%\bag_gui.exe" "%OUT%\" >nul || goto :fail
rem Qt runtime, MinGW runtime and third-party libs (bz2 / lz4 / harfbuzz / icu ...)
copy /y "%BUILD_DIR%\*.dll" "%OUT%\" >nul || goto :fail

rem Qt plugins must keep their subdirectory layout
for %%D in (platforms styles imageformats) do (
  if exist "%BUILD_DIR%\%%D" (
    mkdir "%OUT%\%%D"
    copy /y "%BUILD_DIR%\%%D\*.dll" "%OUT%\%%D\" >nul || goto :fail
  )
)

echo.
echo Done: %OUT%
echo.
dir /b "%OUT%"
exit /b 0

:fail
echo Packaging failed.
exit /b 1
