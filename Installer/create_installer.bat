@echo off
setlocal DisableDelayedExpansion

set "MAKENSIS=makensis.exe"
where /q makensis.exe
if errorlevel 1 (
    set "MAKENSIS=%ProgramFiles(x86)%\NSIS\makensis.exe"
    if not exist "%ProgramFiles(x86)%\NSIS\makensis.exe" (
        echo Install NSIS or add makensis.exe to PATH. >&2
        exit /b 1
    )
)

for %%B in (Bin32 Bin64) do (
    for %%F in (CrysisVR.exe VRMod.dll) do (
        if not exist "%~dp0..\%%B\%%F" (
            echo Missing %%B\%%F. Build both platforms before creating the installer. >&2
            exit /b 1
        )
    )
)

pushd "%~dp0" || exit /b 1
set "CRYSIS_INSTALL_DIR=%~dp0assembly"
dir /al /b 2>nul | findstr /i /x "assembly" >nul
if not errorlevel 1 (
    echo The installer staging directory must be a regular directory. >&2
    goto failed
)
if exist "%CRYSIS_INSTALL_DIR%\" (
    rmdir /s /q "%CRYSIS_INSTALL_DIR%" || goto failed
)

call "%~dp0..\install.bat" || goto failed
call "%~dp0..\install32.bat" || goto failed
"%MAKENSIS%" crysis.nsi || goto failed
popd
exit /b 0

:failed
popd
exit /b 1
