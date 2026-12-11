@echo off
setlocal
cd /d "%~dp0"

rem Gereksinimler (Node.js 22.13+, node_modules); eksik varsa kurulum.bat kurar
call "%~dp0kurulum.bat" /quiet
if errorlevel 1 exit /b 1

:run
node server.js
echo Sunucu kapandi, 3 saniye sonra yeniden baslatiliyor... (Cikmak icin Ctrl+C)
timeout /t 3 /nobreak >nul
goto run
