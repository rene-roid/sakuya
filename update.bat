@echo off
cd /d "%~dp0"
where bun >nul 2>&1
if %errorlevel% neq 0 (
    echo Bun is not installed. Run setup.bat.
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
echo Updating Bun...
bun upgrade
if %errorlevel% neq 0 (
    echo Failed to update Bun. Run "bun upgrade" yourself, then run this script again.
    pause
    exit /b 1
)

echo.
echo Updating dependencies...
bun install
if %errorlevel% neq 0 (
    echo Failed to update dependencies.
    pause
    exit /b 1
)

echo.
echo Update complete. Run run.bat to start the dev server.
pause
