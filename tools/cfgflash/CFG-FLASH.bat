@echo off
REM CFG-FLASH launcher for Windows.
REM
REM Double-click this. On a machine that has never run CFG-FLASH it finds a
REM suitable Python, builds a private virtualenv under .cfgflash\venv and
REM installs the dependencies, then starts the tool. Afterwards it starts
REM straight away.

setlocal
set "HERE=%~dp0"

REM The py launcher is the most reliable way to reach a real Python on Windows;
REM plain "python" often resolves to a store stub or an msys build without pip.
where py >nul 2>&1
if %ERRORLEVEL%==0 (
    py -3 "%HERE%cfgflash.py" %*
    goto done
)

where python >nul 2>&1
if %ERRORLEVEL%==0 (
    python "%HERE%cfgflash.py" %*
    goto done
)

echo.
echo   CFG-FLASH could not find Python on this machine.
echo.
echo   Install Python 3.12 from https://www.python.org/downloads/
echo   and tick "Add python.exe to PATH" during installation.
echo.
pause
exit /b 1

:done
if %ERRORLEVEL% NEQ 0 (
    echo.
    echo   CFG-FLASH exited with code %ERRORLEVEL%.
    pause
)
endlocal
