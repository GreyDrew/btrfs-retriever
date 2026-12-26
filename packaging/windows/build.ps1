<#
  Btrfs Retriever - one-command build for Windows (CLI and GUI).

      powershell -ExecutionPolicy Bypass -File .\build.ps1

  What it does, so you do not have to:
    1. finds the Visual Studio C++ compiler and loads it into this window
    2. finds vcpkg (or downloads it into %LOCALAPPDATA%\vcpkg) for OpenSSL, SQLite, zlib, zstd, LZO
    3. finds Qt 6 for the GUI (builds the GUI when it is found, otherwise just the CLI)
    4. configures and builds a Release build in .\build
    5. installs a ready-to-run copy into .\dist\BtrfsRetriever  (this also copies the Qt DLLs)

  Options:
    -InstallTools   install missing build tools (Visual Studio Build Tools, CMake, Git) with winget
    -Gui            require the GUI (stop with a message if Qt is not found)
    -NoGui          command-line tools only
    -QtPrefix PATH  Qt folder, e.g. C:\Qt\6.8.0\msvc2022_64 (otherwise searched for)
    -Test           also build and run the test suite
    -Clean          delete .\build first
    -Prefix PATH    where to install (default .\dist\BtrfsRetriever)

  The first run is slow (vcpkg compiles OpenSSL once). Later runs take seconds.
#>
[CmdletBinding()]
param(
    [switch]$InstallTools,
    [switch]$Gui,
    [switch]$NoGui,
    [string]$QtPrefix = '',
    [switch]$Test,
    [switch]$Clean,
    [string]$Prefix = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
$Root = $PSScriptRoot
$Build = Join-Path $Root 'build'
if (-not $Prefix) { $Prefix = Join-Path $Root 'dist\BtrfsRetriever' }

$script:CurrentStep = 'start'
function Step($t) { $script:CurrentStep = $t; Write-Host ""; Write-Host "==> $t" -ForegroundColor Cyan }
# Every failure ends here: a loud red banner, the step that failed, and a non-zero exit code.
function Fail($t) {
    $bar = ('#' * 78)
    Write-Host ""
    Write-Host $bar -ForegroundColor Red
    Write-Host "  BUILD FAILED" -ForegroundColor Red
    Write-Host "  Step:  $($script:CurrentStep)" -ForegroundColor Red
    Write-Host "  Why:   $t" -ForegroundColor Red
    Write-Host $bar -ForegroundColor Red
    exit 1
}
function Run {
    param([string]$Exe, [string[]]$Arguments)
    Write-Host "    $Exe $($Arguments -join ' ')" -ForegroundColor DarkGray
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { Fail "'$Exe' failed with exit code $LASTEXITCODE (see the messages above)." }
}
function Have($name) { return [bool](Get-Command $name -ErrorAction SilentlyContinue) }

# Any unexpected error (a typo, a missing command, a permissions problem) also ends loudly.
trap { Fail ("Unexpected error: " + $_.Exception.Message + "`n  " + $_.InvocationInfo.PositionMessage) }

# ---------------------------------------------------------------- 0. sanity
Step 'Preflight checks'
if ($PSVersionTable.PSVersion.Major -lt 5) { Fail 'PowerShell 5 or newer is required.' }
if (-not [Environment]::Is64BitOperatingSystem) { Fail 'A 64-bit Windows is required.' }
if (-not (Test-Path (Join-Path $Root 'CMakeLists.txt'))) { Fail "CMakeLists.txt not found next to build.ps1 ($Root). Run the script from the cloned repository." }
if (-not (Test-Path (Join-Path $Root 'vcpkg.json'))) { Fail 'vcpkg.json not found in the repository root.' }
if ($Root -match '\s') { Write-Host '    note: the path contains spaces; this is supported but a short path is safer.' -ForegroundColor Yellow }
if ($Root.Length -gt 60) { Write-Host "    note: long path ($($Root.Length) chars). If vcpkg fails with path errors, clone to a shorter folder such as C:\src." -ForegroundColor Yellow }

# ---------------------------------------------------------------- 1. compiler
function Find-VisualStudio {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    $p = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($p) { return ($p | Select-Object -First 1) }
    return $null
}

Step 'Checking the build tools'
if (-not $env:VSCMD_VER -or -not (Have 'cl.exe')) {
    $vs = Find-VisualStudio
    if (-not $vs) {
        if ($InstallTools -and (Have 'winget')) {
            Step 'Installing Visual Studio Build Tools (C++). This is several GB and asks for administrator approval.'
            Run 'winget' @('install', '-e', '--id', 'Microsoft.VisualStudio.2022.BuildTools', '--override',
                '--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended')
            $vs = Find-VisualStudio
        }
        if (-not $vs) {
            Fail ("The Visual Studio C++ compiler was not found.`n" +
                  "  Run this script again with -InstallTools (uses winget), or install 'Build Tools for Visual Studio 2022'`n" +
                  "  and tick 'Desktop development with C++'.")
        }
    }
    $bat = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path $bat)) { Fail "vcvars64.bat not found under $vs" }
    cmd /c "`"$bat`" && set" | ForEach-Object {
        if ($_ -match '^(.*?)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
    }
    if (-not (Have 'cl.exe')) { Fail 'cl.exe is still not available after loading the Visual Studio environment.' }
    # Visual Studio ships its own CMake and Ninja; use them when none are installed.
    foreach ($sub in @('Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin', 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja')) {
        $d = Join-Path $vs $sub
        if (Test-Path $d) { $env:PATH = "$env:PATH;$d" }
    }
}
Write-Host '    compiler: OK'

if (-not (Have 'cmake')) {
    if ($InstallTools -and (Have 'winget')) {
        Run 'winget' @('install', '-e', '--id', 'Kitware.CMake')
        Fail 'CMake was installed. Open a NEW PowerShell window and run build.ps1 again.'
    }
    Fail 'CMake not found. Install it (winget install -e --id Kitware.CMake) or run with -InstallTools.'
}
Write-Host '    cmake: OK'

# ---------------------------------------------------------------- 2. vcpkg
Step 'Checking vcpkg (OpenSSL, SQLite, zlib, zstd, LZO)'
$vcpkgRoot = $env:VCPKG_ROOT
if (-not $vcpkgRoot -or -not (Test-Path (Join-Path $vcpkgRoot 'scripts\buildsystems\vcpkg.cmake'))) {
    $vcpkgRoot = Join-Path $env:LOCALAPPDATA 'vcpkg'
    if (-not (Test-Path (Join-Path $vcpkgRoot 'scripts\buildsystems\vcpkg.cmake'))) {
        if (-not (Have 'git')) {
            if ($InstallTools -and (Have 'winget')) {
                Run 'winget' @('install', '-e', '--id', 'Git.Git')
                Fail 'Git was installed. Open a NEW PowerShell window and run build.ps1 again.'
            }
            Fail 'Git is needed to download vcpkg. Install it (winget install -e --id Git.Git) or run with -InstallTools.'
        }
        Step "Downloading vcpkg to $vcpkgRoot (one time, outside the project)"
        Run 'git' @('clone', '--depth', '1', 'https://github.com/microsoft/vcpkg.git', $vcpkgRoot)
        Run (Join-Path $vcpkgRoot 'bootstrap-vcpkg.bat') @('-disableMetrics')
    }
}
$env:VCPKG_ROOT = $vcpkgRoot
$env:VCPKG_DISABLE_METRICS = '1'
Write-Host "    vcpkg: $vcpkgRoot"

# ---------------------------------------------------------------- 3. Qt
$gui = $false
if (-not $NoGui) {
    $qt = $QtPrefix
    if (-not $qt -and $env:Qt6_DIR) { $qt = (Resolve-Path (Join-Path $env:Qt6_DIR '..\..\..')).Path }
    if (-not $qt) {
        $cands = @()
        foreach ($base in @('C:\Qt', (Join-Path $env:USERPROFILE 'Qt'), 'D:\Qt')) {
            if (Test-Path $base) { $cands += Get-ChildItem $base -Directory -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -match '^6\.' } | ForEach-Object { Get-ChildItem $_.FullName -Directory -Filter 'msvc*_64' -ErrorAction SilentlyContinue } }
        }
        $pick = $cands | Sort-Object { $_.Parent.Name } -Descending | Select-Object -First 1
        if ($pick) { $qt = $pick.FullName }
    }
    if ($qt -and (Test-Path (Join-Path $qt 'lib\cmake\Qt6'))) { $gui = $true; $QtPrefix = $qt; Write-Host "    Qt: $qt (GUI will be built)" }
    elseif ($Gui) { Fail "Qt 6 (MSVC 64-bit) was not found. Install it from https://www.qt.io (component 'MSVC 2022 64-bit') or pass -QtPrefix C:\Qt\6.x.x\msvc2022_64" }
    else { Write-Host '    Qt: not found, building the command-line tools only (pass -QtPrefix to add the GUI)' -ForegroundColor Yellow }
}

# ---------------------------------------------------------------- 4. configure + build
if ($Clean -and (Test-Path $Build)) { Remove-Item $Build -Recurse -Force }
$gen = if (Have 'ninja') { 'Ninja' } else { 'NMake Makefiles' }
$guiFlag = if ($gui) { 'ON' } else { 'OFF' }
$testFlag = if ($Test) { 'ON' } else { 'OFF' }

# A build folder left over from a failed attempt remembers the failure; start clean if it has no cache of a good run.
if ((Test-Path (Join-Path $Build 'CMakeCache.txt')) -and -not (Test-Path (Join-Path $Build 'build.ninja')) -and -not (Test-Path (Join-Path $Build 'Makefile'))) {
    Remove-Item $Build -Recurse -Force
}

Step "Configuring ($gen, Release, GUI $guiFlag)  - the first run downloads and builds the libraries, please wait"
$cfg = @('-S', $Root, '-B', $Build, '-G', $gen, '-DCMAKE_BUILD_TYPE=Release',
         "-DCMAKE_TOOLCHAIN_FILE=$($vcpkgRoot -replace '\\','/')/scripts/buildsystems/vcpkg.cmake",
         "-DBTRFS_RETRIEVER_BUILD_GUI=$guiFlag", "-DBTRFS_RETRIEVER_BUILD_TESTS=$testFlag")
if ($gui) { $cfg += "-DCMAKE_PREFIX_PATH=$QtPrefix" }
Run 'cmake' $cfg

Step 'Building'
Run 'cmake' @('--build', $Build)

if ($Test) {
    Step 'Running the tests'
    Run 'ctest' @('--test-dir', $Build, '--output-on-failure')
}

# ---------------------------------------------------------------- 5. install a runnable copy
Step "Installing a ready-to-run copy to $Prefix"
Run 'cmake' @('--install', $Build, '--prefix', $Prefix)

Step 'Verifying the result'
$cli = Join-Path $Prefix 'bin\bfr-cli.exe'
if (-not (Test-Path $cli)) { Fail "bfr-cli.exe was not installed at $cli" }
$ver = & $cli --version
if ($LASTEXITCODE -ne 0) { Fail "bfr-cli.exe was built but does not run (exit code $LASTEXITCODE). Missing DLLs next to it are the usual cause." }
Write-Host "    $ver"
if ($gui) {
    $guiExe = Join-Path $Prefix 'bin\btrfs-retriever.exe'
    if (-not (Test-Path $guiExe)) { Fail "The GUI was requested but btrfs-retriever.exe was not installed at $guiExe" }
    if (-not (Test-Path (Join-Path $Prefix 'bin\Qt6Widgets.dll'))) { Fail 'The GUI was installed without the Qt DLLs (Qt6Widgets.dll is missing next to it). The Qt deploy step did not run; check the messages from the install step above.' }
    Write-Host '    GUI files present, Qt DLLs present'
}

Write-Host ""
Write-Host 'Done.' -ForegroundColor Green
Write-Host "  CLI:  $Prefix\bin\bfr-cli.exe"
if ($gui) { Write-Host "  GUI:  $Prefix\bin\btrfs-retriever.exe" }
Write-Host "  Try:  & '$Prefix\bin\bfr-cli.exe' --version"
