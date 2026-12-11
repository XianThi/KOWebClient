@echo off
setlocal EnableExtensions
rem Builds Manager.sln as Release / Win32 (x86).
rem Usage: build.bat [/nopause]
cd /d "%~dp0"

set "NOPAUSE="
if /i "%~1"=="/nopause" set "NOPAUSE=1"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "MSBUILD="
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do (
        if not defined MSBUILD set "MSBUILD=%%i"
    )
)
if not defined MSBUILD (
    echo [ERROR] MSBuild.exe not found.
    echo         Install Visual Studio with the "Desktop development with C++" workload.
    echo         vswhere: "%VSWHERE%"
    set "RC=1"
    goto :end
)

echo Using MSBuild: "%MSBUILD%"
echo Building Manager.sln  Release ^| Win32 ...
"%MSBUILD%" "Manager.sln" /p:Configuration=Release /p:Platform=Win32 /m /v:minimal /nologo
set "RC=%ERRORLEVEL%"

if "%RC%"=="0" (
    echo.
    echo [OK] Build succeeded: "%~dp0Bin\Win32\Release\Manager.exe"
) else (
    echo.
    echo [ERROR] Build failed with exit code %RC%.
)

:end
if not defined NOPAUSE pause
endlocal & exit /b %RC%
