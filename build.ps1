$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $ProjectRoot 'build'

$MingwBin = 'D:\CLion 2026.1.2\bin\mingw\bin'
if (Test-Path $MingwBin) {
    $env:PATH = "$MingwBin;$env:PATH"
}

cmake -S $ProjectRoot -B $BuildDir -G Ninja -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
cmake --build $BuildDir --config Release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Copy-Item -LiteralPath (Join-Path $BuildDir 'PadBridge.exe') -Destination (Join-Path $ProjectRoot 'PadBridge.exe') -Force
Write-Host "`nBuild succeeded: $(Join-Path $ProjectRoot 'PadBridge.exe')" -ForegroundColor Green
