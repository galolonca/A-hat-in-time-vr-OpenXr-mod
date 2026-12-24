@echo off
setlocal
set "DST=%~1"

if not "%DST%"=="" goto :remove

for %%P in (
    "C:\Program Files (x86)\Steam\steamapps\common\HatinTime\Binaries\Win64"
    "D:\SteamLibrary\steamapps\common\HatinTime\Binaries\Win64"
    "E:\SteamLibrary\steamapps\common\HatinTime\Binaries\Win64"
    "D:\Steam\steamapps\common\HatinTime\Binaries\Win64"
    "C:\SteamLibrary\steamapps\common\HatinTime\Binaries\Win64"
) do (
    if exist "%%~P\HatinTimeGame.exe" (
        set "DST=%%~P"
        goto :remove
    )
)

echo ERROR: Could not auto-detect A Hat in Time Binaries\Win64 folder.
echo Usage: uninstall.bat "C:\path\to\HatinTime\Binaries\Win64"
exit /b 1

:remove
if not exist "%DST%" (
    echo ERROR: Directory not found: %DST%
    exit /b 1
)
if exist "%DST%\d3d9.dll" del /F "%DST%\d3d9.dll"
if exist "%DST%\HatInTimeVR.log" del /F "%DST%\HatInTimeVR.log"
echo Removed HatInTimeVR d3d9.dll from %DST% (HatInTimeVR.ini kept; delete manually if desired).
