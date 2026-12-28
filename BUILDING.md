# Crysis VR Mod

## Local release build

Install Visual Studio 2022 or 2026 with **Desktop development with C++**, the Windows SDK, and CMake support. Visual Studio 2026 also needs the **MSVC v143 x64/x86 build tools (v14.44)** component because the CryENGINE 2 SDK uses an older MSVC header.

Run the build from PowerShell in the repository root.

```powershell
.\build.ps1
```

This builds the launcher and mod DLL for both platforms in `Bin64` and `Bin32`. Use `-Platform x64` or `-Platform Win32` for one platform.

Use `-Rebuild` for a clean build of the mod DLL. The script allows one build per platform in each checkout. It rebuilds the DLL automatically after an interrupted or failed MSBuild run to keep object files consistent with shared headers.

Use `-InstallDir 'D:\Games\Crysis'` or set `CRYSIS_INSTALL_DIR` to copy the files to an existing Crysis installation. Without an install directory, the build only writes to the repository.

## Building from the IDE

With Visual Studio 2022, open `Code\CrysisMod.sln` to build the mod DLL. If `CRYSIS_INSTALL_DIR` is set, the DLL project also copies the mod files to that directory. The launcher is a separate CMake project under `Code\ThirdParty\c1-launcher`.

## Installer

Build both platforms and install NSIS. Then run `Installer\create_installer.bat` to assemble the files and create the installer in `Installer`.
