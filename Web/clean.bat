@echo off
setlocal EnableExtensions
rem Removes installed packages and generated files.
rem Sources, public, config.json, service-servers.json and data (database) are not touched.
rem Packages are reinstalled by kurulum.bat (start.bat calls it automatically).
rem Usage: clean.bat [/nopause]
cd /d "%~dp0"

set "NOPAUSE="
if /i "%~1"=="/nopause" set "NOPAUSE=1"

call :rmdir "node_modules"
call :rmdir "managers\builds"
call :rmdir "clanmarks"

for %%f in ("npm-debug.log*" "*.log" "data\*.tmp" "lib\*.tmp") do (
    if exist "%%~f" (
        del /f /q "%%~f" && echo Removed file: %%~f
    )
)

echo Clean finished.
if not defined NOPAUSE pause
endlocal & exit /b 0

:rmdir
if exist "%~1\" (
    rmdir /s /q "%~1"
    if exist "%~1\" (
        echo [WARN] Could not remove: %~1  ^(file in use?^)
    ) else (
        echo Removed folder: %~1
    )
)
exit /b 0
