$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $ProjectRoot 'build-desktop'

$MingwBin = 'D:\CLion 2026.1.2\bin\mingw\bin'
if (Test-Path $MingwBin) {
    $env:PATH = "$MingwBin;$env:PATH"
}

cmake -S $ProjectRoot -B $BuildDir -G Ninja -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
cmake --build $BuildDir --config Release --parallel 4
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

foreach ($name in 'PadBridge.exe', 'PadBridgeUI.exe') {
    Copy-Item -LiteralPath (Join-Path $BuildDir $name) -Destination (Join-Path $ProjectRoot $name) -Force
}
Write-Host "Build succeeded. Open $(Join-Path $ProjectRoot 'PadBridgeUI.exe')" -ForegroundColor Green
