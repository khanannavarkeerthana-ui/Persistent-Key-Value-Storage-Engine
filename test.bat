@echo off
setlocal
cd /d "%~dp0"

REM Rebuild first so tests always run against the current source files.
call build.bat
if errorlevel 1 exit /b 1

echo.
echo Running DurableKV automated tests...
durablekv.exe --test
set TEST_RESULT=%errorlevel%
echo.
if "%TEST_RESULT%"=="0" (
    echo All tests passed.
) else (
    echo Some tests failed. Read the test output above.
)
pause
exit /b %TEST_RESULT%
