[CmdletBinding()]
param(
    [ValidateSet('x64', 'Win32')]
    [string[]] $Platform = @('x64', 'Win32'),
    [string] $InstallDir = $env:CRYSIS_INSTALL_DIR,
    [switch] $Rebuild
)

$ErrorActionPreference = 'Stop'

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'Install Visual Studio 2022 or 2026 with the Desktop development with C++ workload.'
}
$visualStudio = & $vswhere -latest -products '*' -version '[17.0,19.0)' `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json | ConvertFrom-Json
if (-not $visualStudio) {
    throw 'Visual Studio 2022 or 2026 with the x64/x86 C++ build tools was not found.'
}

$vsPath = $visualStudio.installationPath
if (([version] $visualStudio.installationVersion).Major -eq 18) {
    $generator = 'Visual Studio 18 2026'
    $toolset = 'v145'
} else {
    $generator = 'Visual Studio 17 2022'
    $toolset = 'v143'
}

# The CryENGINE 2 SDK uses MSVC's legacy hash_map header.
$compiler = Get-ChildItem -LiteralPath (Join-Path $vsPath 'VC/Tools/MSVC') -Directory |
    Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'include/hash_map') } |
    Sort-Object { [version] $_.Name } -Descending | Select-Object -First 1
if (-not $compiler) {
    throw 'Install the MSVC v143 x64/x86 14.44 component alongside your current C++ tools.'
}

$msbuild = Join-Path $vsPath 'MSBuild/Current/Bin/amd64/MSBuild.exe'
$cmake = Join-Path $vsPath 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
if (-not (Test-Path -LiteralPath $cmake)) {
    $cmake = (Get-Command cmake.exe -ErrorAction Stop).Source
}
if ($InstallDir) {
    $InstallDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($InstallDir)
}

$launcherSource = Join-Path $PSScriptRoot 'Code/ThirdParty/c1-launcher'
function Invoke-CrysisPlatformBuild([string] $targetPlatform, [System.IO.FileStream] $buildState) {
    $launcherBuild = Join-Path $PSScriptRoot ".vs/launcher-$toolset-$targetPlatform"
    & $cmake -S $launcherSource -B $launcherBuild -G $generator -A $targetPlatform `
        -T "$toolset,host=x64" "-DCMAKE_GENERATOR_INSTANCE=$vsPath"
    if ($LASTEXITCODE -ne 0) { throw "Could not configure the $targetPlatform launcher." }

    & $cmake --build $launcherBuild --config Release --target CrysisVR --parallel 1
    if ($LASTEXITCODE -ne 0) { throw "Could not build the $targetPlatform launcher." }

    $modArgs = @(
        (Join-Path $PSScriptRoot 'Code/CrysisMod.sln'),
        '/p:Configuration=Release', "/p:Platform=$targetPlatform", "/p:PlatformToolset=$toolset",
        "/p:VCToolsVersion=$($compiler.Name)", '/p:PostBuildEventUseInBuild=false',
        '/nologo', '/v:minimal', '/nodeReuse:false', '/m:1', '/p:CrysisSerialCompile=true'
    )
    if ($targetPlatform -eq 'Win32') {
        $modArgs += "/p:LinkToolPath=$(Join-Path $compiler.FullName 'bin/Hostx64/x86')"
    }
    # A failed compile can leave incomplete header dependencies in CL.read.1.tlog.
    # Keep the marker until MSBuild succeeds, including across interrupted runs.
    if ($Rebuild -or $buildState.Length -ne 0) {
        $modArgs += '/t:Rebuild'
    }
    $buildState.SetLength(1)
    & $msbuild @modArgs
    if ($LASTEXITCODE -ne 0) { throw "Could not build the $targetPlatform mod DLL." }
    $buildState.SetLength(0)

    if ($InstallDir) {
        & (Join-Path $PSScriptRoot 'install.bat') $targetPlatform $InstallDir
        if ($LASTEXITCODE -ne 0) { throw "Could not copy the $targetPlatform mod to $InstallDir." }
    }
}

$stateDir = [System.IO.Directory]::CreateDirectory((Join-Path $PSScriptRoot '.vs'))
foreach ($targetPlatform in $Platform) {
    # Two builds must never write the same platform's objects, PDB and tracking logs.
    $statePath = Join-Path $stateDir.FullName "VRMod-$targetPlatform.build"
    $state = [System.IO.File]::Open($statePath, 'OpenOrCreate', 'ReadWrite', 'None')
    try {
        Invoke-CrysisPlatformBuild $targetPlatform $state
    } finally {
        $state.Dispose()
    }
}
