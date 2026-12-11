@echo off
setlocal EnableExtensions
rem Removes all build output including intermediates (x64 and Win32).
rem Sources, ThirdParty, .sln, .vcxproj and .filters are not touched.
rem Usage: clean.bat [/nopause]
cd /d "%~dp0"

set "NOPAUSE="
if /i "%~1"=="/nopause" set "NOPAUSE=1"

call :rmdir "Bin"
call :rmdir "Obj"
call :rmdir ".vs"
call :rmdir "x64"
call :rmdir "Win32"
call :rmdir "Debug"
call :rmdir "Release"
call :rmdir "Manager\x64"
call :rmdir "Manager\Win32"
call :rmdir "Manager\Debug"
call :rmdir "Manager\Release"

for %%f in ("*.user" "Manager\*.user") do (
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
