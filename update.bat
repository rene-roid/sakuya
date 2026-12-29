@echo off
cd /d "%~dp0"
where git >nul 2>&1
if %errorlevel% neq 0 (
    echo Git is not installed. Get Git first.
    pause
    exit /b 1
)

echo Pulling changes...
git pull
rem cmd reads this file by position, and the pull may just have replaced it: when changing anything above,
rem keep the length up to here the same, or an update from an older version goes on in the middle of a line.
if %errorlevel% neq 0 (
    echo Failed to pull latest changes.
    pause
    exit /b 1
)

echo.
powershell -NoProfile -ExecutionPolicy Bypass -File cpp\tools\get.ps1
if %errorlevel% neq 0 (
    pause
    exit /b 1
)

echo.
echo Update complete. Run run.bat to start Sakuya.
pause
