@echo off
setlocal
if "%~1"=="" (
  echo Usage: build.cmd ^<Cabbird SDK root^>
  echo Example: build.cmd C:\Cabbird-sdk
  exit /b 1
)
cmake --preset windows-vs2022 "-DCabbirdSDK_DIR=%~1\lib\cmake\CabbirdSDK"
if errorlevel 1 exit /b %errorlevel%
cmake --build --preset windows-relwithdebinfo
if errorlevel 1 exit /b %errorlevel%
echo.
echo Package: %~dp0.build\windows-vs2022\packages\MapExplorationSync
