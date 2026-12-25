@echo off
setlocal DisableDelayedExpansion

set "BIN_DIR=Bin64"
set "HAPTICS_DIR=win64"
set "FORCETUBE_DLL=ForceTubeVR_API_x64.dll"
if /i "%~1"=="Win32" (
    set "BIN_DIR=Bin32"
    set "HAPTICS_DIR=win32"
    set "FORCETUBE_DLL=ForceTubeVR_API_x32.dll"
) else if /i not "%~1"=="x64" if not "%~1"=="" (
    echo Unknown platform "%~1". Use x64 or Win32. >&2
    exit /b 1
)

if not "%~2"=="" set "CRYSIS_INSTALL_DIR=%~2"
if not defined CRYSIS_INSTALL_DIR (
    echo Set CRYSIS_INSTALL_DIR or pass an install directory. >&2
    exit /b 1
)

set "SOURCE_DIR=%~dp0"
set "VRMOD_INSTALL_DIR=%CRYSIS_INSTALL_DIR%\Mods\VRMod"
if not exist "%SOURCE_DIR%%BIN_DIR%\VRMod.dll" (
    echo Missing "%SOURCE_DIR%%BIN_DIR%\VRMod.dll". Build the mod first. >&2
    exit /b 1
)
if not exist "%VRMOD_INSTALL_DIR%\%BIN_DIR%\" (
    mkdir "%VRMOD_INSTALL_DIR%\%BIN_DIR%" || exit /b 1
)
if not exist "%CRYSIS_INSTALL_DIR%\%BIN_DIR%\" (
    mkdir "%CRYSIS_INSTALL_DIR%\%BIN_DIR%" || exit /b 1
)

copy /y "%SOURCE_DIR%%BIN_DIR%\VRMod.dll" "%VRMOD_INSTALL_DIR%\%BIN_DIR%\" || exit /b 1
if exist "%SOURCE_DIR%%BIN_DIR%\CrysisVR.exe" (
    copy /y "%SOURCE_DIR%%BIN_DIR%\CrysisVR.exe" "%CRYSIS_INSTALL_DIR%\%BIN_DIR%\" || exit /b 1
)
copy /y "%SOURCE_DIR%Code\ThirdParty\bhaptics\bin\%HAPTICS_DIR%\haptic_library.dll" "%CRYSIS_INSTALL_DIR%\%BIN_DIR%\" || exit /b 1
copy /y "%SOURCE_DIR%Code\ThirdParty\ForceTubeVR\bin\%FORCETUBE_DLL%" "%CRYSIS_INSTALL_DIR%\%BIN_DIR%\" || exit /b 1
copy /y "%SOURCE_DIR%*.xml" "%VRMOD_INSTALL_DIR%\" || exit /b 1
xcopy /i /s /y "%SOURCE_DIR%Game" "%VRMOD_INSTALL_DIR%\Game" || exit /b 1
copy /y "%SOURCE_DIR%README.md" "%VRMOD_INSTALL_DIR%\" || exit /b 1
copy /y "%SOURCE_DIR%LICENSE.txt" "%VRMOD_INSTALL_DIR%\" || exit /b 1
exit /b 0
