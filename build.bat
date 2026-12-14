@echo off
setlocal
cd /d "%~dp0"

REM The source modules stay in separate files under src/.
REM durablekv.c includes them in the correct order, so compile that file only.

where gcc >nul 2>nul
if %errorlevel%==0 (
    echo Building DurableKV with GCC / MinGW-w64...
    gcc -O2 -Wall -Wextra -o durablekv.exe src\durablekv.c -lws2_32
    if errorlevel 1 goto build_failed
    goto build_ok
)

where cl >nul 2>nul
if %errorlevel%==0 (
    echo Building DurableKV with Microsoft C compiler...
    cl /nologo /O2 /Fe:durablekv.exe src\durablekv.c ws2_32.lib
    if errorlevel 1 goto build_failed
    goto build_ok
)

echo No C compiler found. Install MinGW-w64 GCC or use the included durablekv.exe.
exit /b 1

:build_failed
echo Build FAILED. Read the compiler error above.
exit /b 1

:build_ok
echo Build successful: durablekv.exe
endlocal
