@echo off
rem "Run as administrator" starts in the Windows folder, not here.
cd /d "%~dp0"
setlocal enabledelayedexpansion

if exist "%USERPROFILE%\.sakuya\" (
    echo Data folder: %USERPROFILE%\.sakuya ^(already set up^)
) else if exist "apps\server\data\tbge.db" (
    echo Data folder: apps\server\data ^(existing database found^)
    echo Move it to %USERPROFILE%\.sakuya any time from Settings ^> System in the web UI.
) else (
    echo Where should Sakuya keep its data ^(database, thumbnails, uploads, downloads^)?
    echo   1^) %USERPROFILE%\.sakuya - survives reinstalling or moving the app folder ^(recommended^)
    echo   2^) apps\server\data - inside this project folder
    set /p data_choice="Choice [1]: "
    if "!data_choice!"=="2" (
        mkdir "apps\server\data" 2>nul
        echo Using apps\server\data.
    ) else (
        mkdir "%USERPROFILE%\.sakuya" 2>nul
        echo Using %USERPROFILE%\.sakuya.
    )
)
echo.

powershell -NoProfile -ExecutionPolicy Bypass -File cpp\tools\get.ps1
if %errorlevel% neq 0 (
    pause
    exit /b 1
)
if not exist sakuya.config.json copy sakuya.config.example.json sakuya.config.json >nul

echo.
echo Setup complete. Edit sakuya.config.json to configure Sakuya, then run run.bat.
pause
