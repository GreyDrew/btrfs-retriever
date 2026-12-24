# Install the project manifest dependencies through vcpkg. Set VCPKG_ROOT to its checkout.
$ErrorActionPreference = 'Stop'
if (-not $env:VCPKG_ROOT) { throw 'Set VCPKG_ROOT to your vcpkg checkout' }

$projectRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Push-Location $projectRoot
try {
    & (Join-Path $env:VCPKG_ROOT 'vcpkg.exe') install --triplet x64-windows
    if ($LASTEXITCODE -ne 0) {
        throw "vcpkg install failed with exit code $LASTEXITCODE"
    }
}
finally {
    Pop-Location
}
