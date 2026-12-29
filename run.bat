@echo off
rem "Run as administrator" starts in the Windows folder, not here.
cd /d "%~dp0"

rem Port, bind address, login and resource limits all come from sakuya.config.json (created with the
rem defaults on first run). The address to open is printed below.
if not exist bin\sakuya-server.exe powershell -NoProfile -ExecutionPolicy Bypass -File cpp\tools\get.ps1
if exist bin\sakuya-server.exe bin\sakuya-server.exe
pause
