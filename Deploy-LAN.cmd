@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\deploy_lan.ps1" %*
set "deployExit=%ERRORLEVEL%"
echo.
pause
exit /b %deployExit%
