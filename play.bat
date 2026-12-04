@echo off
setlocal
title Lixian 2.0 Web Chess Board

cd /d "%~dp0"

where node >nul 2>nul
if errorlevel 1 (
    echo [ERROR] Node.js not found. Please install Node.js 18+ from https://nodejs.org/
    pause
    exit /b 1
)

if not exist "%~dp0lixian.exe" (
    echo [INFO] lixian.exe not found. Building with build_win.ps1...
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build_win.ps1"
    if errorlevel 1 (
        echo [ERROR] Build failed.
        pause
        exit /b 1
    )
)

if "%PORT%"=="" set "PORT=8787"
set "LIXIAN_OPEN_BROWSER=1"
if /i "%~1"=="--no-browser" set "LIXIAN_OPEN_BROWSER=0"

echo ========================================================
echo   Lixian 2.0 (NNUE v3) - Local Web Chess Board
echo   URL: http://127.0.0.1:%PORT%
echo   Close this window or press Ctrl+C to stop the engine.
echo ========================================================
echo.

node "%~dp0ui\server.mjs"
if errorlevel 1 (
    echo.
    echo [ERROR] Lixian server exited with an error.
    pause
)
endlocal
