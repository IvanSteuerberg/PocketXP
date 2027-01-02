@echo off
setlocal EnableExtensions EnableDelayedExpansion

rem SPDX-License-Identifier: MIT
rem PocketXP Windows Drag-and-Drop Packer for Nintendo 3DS
rem Drag any RGSS1 game folder or .rgssad archive onto this script to produce
rem a compact, verified .pxp archive ready for sdmc:/3ds/pocketxp/games/.

if "%~1"=="" (
    echo ==============================================================
    echo   PocketXP Drag-and-Drop Packer for Nintendo 3DS
    echo ==============================================================
    echo.
    echo Usage:
    echo   Drag and drop an RGSS1 game folder or .rgssad archive onto
    echo   this pack-for-3ds.bat file, or run:
    echo     pack-for-3ds.bat "C:\path\to\game_folder"
    echo.
    pause
    exit /b 1
)

set "INPUT_PATH=%~1"
if "%INPUT_PATH:~-1%"=="\" set "INPUT_PATH=%INPUT_PATH:~0,-1%"
for %%I in ("%INPUT_PATH%") do (
    set "BASE_NAME=%%~nI"
    set "PARENT_DIR=%%~dpI"
)
if "%BASE_NAME%"=="" set "BASE_NAME=game"
set "OUTPUT_PXP=%PARENT_DIR%%BASE_NAME%.pxp"

set "SCRIPT_DIR=%~dp0"
set "PXP_PACK="
if exist "%SCRIPT_DIR%pxp-pack.exe" set "PXP_PACK=%SCRIPT_DIR%pxp-pack.exe"
if not defined PXP_PACK if exist "%SCRIPT_DIR%..\build-host\pxp-pack.exe" set "PXP_PACK=%SCRIPT_DIR%..\build-host\pxp-pack.exe"
if not defined PXP_PACK if exist "%SCRIPT_DIR%..\build-host\Release\pxp-pack.exe" set "PXP_PACK=%SCRIPT_DIR%..\build-host\Release\pxp-pack.exe"
if not defined PXP_PACK if exist "%SCRIPT_DIR%..\build\Release\pxp-pack.exe" set "PXP_PACK=%SCRIPT_DIR%..\build\Release\pxp-pack.exe"
if not defined PXP_PACK if exist "%SCRIPT_DIR%..\pxp-pack.exe" set "PXP_PACK=%SCRIPT_DIR%..\pxp-pack.exe"
if not defined PXP_PACK (
    for %%P in (pxp-pack.exe) do set "PXP_PACK=%%~$PATH:P"
)

if not defined PXP_PACK (
    echo [ERROR] Could not locate pxp-pack.exe next to this script, in build-host\, or on PATH.
    echo         Build pxp-pack or place pxp-pack.exe beside pack-for-3ds.bat and try again.
    echo.
    pause
    exit /b 1
)

echo ==============================================================
echo   PocketXP Compact New 3DS Packer
echo ==============================================================
echo   Tool   : "%PXP_PACK%"
echo   Input  : "%INPUT_PATH%"
echo   Output : "%OUTPUT_PXP%"
echo   Preset : Compact New 3DS (ETC1A4 + LZ4 + Hybrid <= 22050 Hz + Verify)
echo ==============================================================
echo.

"%PXP_PACK%" "%INPUT_PATH%" -o "%OUTPUT_PXP%" --tex-format etc1a4 --compress-tex lz4 --audio-mode hybrid --audio-max-rate 22050 --verify
set "EXIT_CODE=%ERRORLEVEL%"

echo.
if "%EXIT_CODE%"=="0" (
    echo [OK] Packed and verified successfully!
    echo      Copy "%OUTPUT_PXP%" to:
    echo        sdmc:\3ds\pocketxp\games\%BASE_NAME%.pxp
) else (
    echo [FAIL] pxp-pack exited with error code %EXIT_CODE%.
)

echo.
pause
exit /b %EXIT_CODE%
