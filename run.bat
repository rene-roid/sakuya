@echo off
rem "Run as administrator" starts in the Windows folder, not here.
cd /d "%~dp0"

where bun >nul 2>&1
if %errorlevel% neq 0 (
    echo Bun is not installed. Run setup.bat first.
    pause
    exit /b 1
)

bun install
if %errorlevel% neq 0 (
    echo Failed to install dependencies.
    pause
    exit /b 1
)

rem Ports, bind address, login and resource limits all come from sakuya.config.json (created with
rem the defaults on first run). The server and web URLs are printed below once each is up.
bun dev
pause
