# Builds ThrottleFeel.asi with MinGW g++ (C++20).
# -ViseInclude points at VISE's sdk\include folder.
param(
    [Parameter(Mandatory = $true)][string]$ViseInclude
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$out = Join-Path $root 'out'
New-Item -ItemType Directory -Force $out | Out-Null

g++ -std=c++20 -O2 -Wall -Wextra -o (Join-Path $out 'test_rewrite.exe') (Join-Path $root 'tests\test_rewrite.cpp')
if ($LASTEXITCODE) { throw 'test build failed' }
& (Join-Path $out 'test_rewrite.exe')
if ($LASTEXITCODE) { throw 'tests failed' }

g++ -std=c++20 -O2 -Wall -Wextra -shared -static -static-libgcc -static-libstdc++ `
    -I $ViseInclude -o (Join-Path $out 'ThrottleFeel.asi') (Join-Path $root 'src\plugin.cpp') -lhid -lsetupapi
if ($LASTEXITCODE) { throw 'plugin build failed' }
Copy-Item (Join-Path $root 'ThrottleFeel.ini') $out -Force
Write-Host "Built $out\ThrottleFeel.asi"
