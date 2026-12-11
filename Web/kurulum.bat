@echo off
setlocal EnableExtensions
cd /d "%~dp0"
chcp 65001 >nul
rem KO Manager Web - gereksinim denetimi ve kurulum
rem   Node.js (22.13+, yerlesik SQLite) yoksa / eskiyse winget ile kurmayi teklif eder,
rem   eksik ya da uyumsuz node_modules paketlerini npm ile kurar.
rem   Kullanim: kurulum.bat          (sorar)
rem             kurulum.bat /quiet   (start.bat'tan: yalnizca gerektiginde konusur)
set "QUIET="
if /i "%~1"=="/quiet" set "QUIET=1"

if not defined QUIET echo ============================================================
if not defined QUIET echo  KO Manager Web - kurulum denetimi
if not defined QUIET echo ============================================================

rem ---------------------------------------------------------------- 1) Node.js
where node >nul 2>nul
if errorlevel 1 goto need_node
node -e "const [a,b]=process.versions.node.split('.').map(Number);process.exit(a>22||(a===22&&b>=13)?0:1)" >nul 2>nul
if errorlevel 1 goto need_node
goto node_ok

:need_node
echo Node.js bulunamadi ya da surumu eski (22.13 veya ustu gerekli).
where winget >nul 2>nul
if errorlevel 1 goto node_manual
set "ANSWER="
set /p ANSWER="Node.js LTS winget ile kurulsun mu? (E/H): "
if /i not "%ANSWER%"=="E" goto node_manual
winget install --id OpenJS.NodeJS.LTS -e --accept-package-agreements --accept-source-agreements
if errorlevel 1 goto node_manual
echo.
echo Node.js kuruldu. Yeni PATH'in gecerli olmasi icin bu pencereyi kapatip kurulum.bat'i yeniden calistirin.
pause
exit /b 1
:node_manual
echo https://nodejs.org adresinden Node.js LTS (22.13 veya ustu) kurup bu dosyayi yeniden calistirin.
pause
exit /b 1
:node_ok

where npm >nul 2>nul
if errorlevel 1 (
    echo npm bulunamadi. Node.js kurulumunu onarin ^(npm Node.js ile birlikte gelir^).
    pause
    exit /b 1
)

rem ---------------------------------------------------------------- 2) Denetim
if defined QUIET (
    node tools\check-deps.js >nul
) else (
    node tools\check-deps.js
)
set "CHECK=%ERRORLEVEL%"
if "%CHECK%"=="0" goto ready
if "%CHECK%"=="1" (
    if defined QUIET node tools\check-deps.js
    echo Kurulum tamamlanamadi; yukaridaki HATA satirlarini giderin.
    pause
    exit /b 1
)

rem ---------------------------------------------------------------- 3) Eksik paketler
echo Eksik / uyumsuz paketler kuruluyor (npm install)...
call npm install --omit=dev --no-audit --no-fund
if errorlevel 1 (
    echo npm install basarisiz oldu. Internet baglantisini kontrol edip tekrar deneyin.
    pause
    exit /b 1
)
node tools\check-deps.js
if errorlevel 1 (
    echo Paketler kuruldu ama denetim hala basarisiz.
    pause
    exit /b 1
)

:ready
if not defined QUIET (
    echo.
    echo Hazir. Paneli baslatmak icin start.bat
    pause
)
exit /b 0
