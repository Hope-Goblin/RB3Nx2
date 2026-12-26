@echo off
rem Rock Band 3 for the Switch 2, from your own Xbox 360 disc image. START HERE.txt lists the tools it needs.
setlocal
title Rock Band 3 for the Switch 2
cd /d "%~dp0"
set "PY=python"
where py >nul 2>&1 && set "PY=py -3"
%PY% --version >nul 2>&1 || goto nopython
%PY% switch2\make_game.py %* || goto failed
start "" "%cd%\build\my-game\sd-card"
goto end
:nopython
echo Python was not found. Install it from https://www.python.org/downloads/ with "Add python.exe to PATH" ticked.
goto end
:failed
echo.
echo It did not finish. The lines above say why. What was done is kept: you can simply try again.
:end
echo.
pause
