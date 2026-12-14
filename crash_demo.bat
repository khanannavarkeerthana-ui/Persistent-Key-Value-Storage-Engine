@echo off
cd /d "%~dp0"
call build.bat
if errorlevel 1 exit /b 1
echo This starts DurableKV with a SIMULATED POWER CUT: the server dies in the middle of the first RUN that writes 3 or more lines.
echo Queue a transaction (MULTI ... EXEC), press Run, then start run.bat again and look at the queue.
pause
durablekv.exe --crash-after-lines 3
pause
