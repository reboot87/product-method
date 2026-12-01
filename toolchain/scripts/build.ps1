param([string]$Preset = "dev")

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))

Write-Host "[build] preset: $Preset"
& cmake --preset $Preset -S $Root
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& cmake --build --preset $Preset
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($Preset -eq 'mingw-cross') {
    Write-Host "[build] cross-compiled binaries cannot run on this host; skipping ctest"
} else {
    & ctest --preset $Preset
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host "[build] done. artifacts: $Root/build/$Preset/bin"
