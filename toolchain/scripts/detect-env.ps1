Write-Host "=== OS ==="
[System.Environment]::OSVersion.VersionString

Write-Host "=== CMake ==="
$cmake = Get-Command cmake -ErrorAction SilentlyContinue
if ($cmake) { & cmake --version | Select-Object -First 1 } else { Write-Host "not found" }

Write-Host "=== Build tools ==="
foreach ($tool in @("ninja", "mingw32-make", "make")) {
    $cmd = Get-Command $tool -ErrorAction SilentlyContinue
    if ($cmd) { Write-Host "$tool : $($cmd.Source)" } else { Write-Host "$tool : not found" }
}

Write-Host "=== C++ compilers ==="
foreach ($cxx in @("g++", "clang++", "cl")) {
    $cmd = Get-Command $cxx -ErrorAction SilentlyContinue
    if ($cmd) { Write-Host "$cxx : $($cmd.Source)" }
}

Write-Host "=== Git ==="
$git = Get-Command git -ErrorAction SilentlyContinue
if ($git) { & git --version } else { Write-Host "not found" }
