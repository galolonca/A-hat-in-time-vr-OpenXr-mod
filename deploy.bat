@echo off
setlocal
set "SRC=%~dp0build\Release\d3d9.dll"
set "DST=%~1"

if not "%DST%"=="" goto :found_check

for %%P in (
    "C:\Program Files (x86)\Steam\steamapps\common\HatinTime\Binaries\Win64"
    "D:\SteamLibrary\steamapps\common\HatinTime\Binaries\Win64"
    "E:\SteamLibrary\steamapps\common\HatinTime\Binaries\Win64"
    "D:\Steam\steamapps\common\HatinTime\Binaries\Win64"
    "C:\SteamLibrary\steamapps\common\HatinTime\Binaries\Win64"
) do (
    if exist "%%~P\HatinTimeGame.exe" (
        set "DST=%%~P"
        goto :found_check
    )
)

echo ERROR: Could not auto-detect A Hat in Time Binaries\Win64 folder.
echo Usage: deploy.bat "C:\path\to\HatinTime\Binaries\Win64"
exit /b 1

:found_check
if not exist "%DST%\HatinTimeGame.exe" (
    echo ERROR: HatinTimeGame.exe not found in: %DST%
    echo Usage: deploy.bat "C:\path\to\HatinTime\Binaries\Win64"
    exit /b 1
)
if not exist "%SRC%" (
    echo ERROR: Build output not found: %SRC%
    exit /b 1
)
copy /Y "%SRC%" "%DST%\d3d9.dll"
if errorlevel 1 exit /b 1
if not exist "%DST%\HatInTimeVR.ini" (
    if exist "%~dp0HatInTimeVR.ini" copy /Y "%~dp0HatInTimeVR.ini" "%DST%\HatInTimeVR.ini"
)
echo Deployed HatInTimeVR d3d9.dll to %DST%
