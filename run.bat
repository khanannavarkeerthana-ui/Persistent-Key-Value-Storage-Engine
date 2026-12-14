@echo off
setlocal
cd /d "%~dp0"

REM Rebuild from the separate src modules before starting the server.
call build.bat
if errorlevel 1 exit /b 1

durablekv.exe
endlocal
