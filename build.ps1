$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $ProjectRoot 'build-desktop'

if (-not (Get-Command g++.exe -CommandType Application -ErrorAction SilentlyContinue)) {
    $Candidates = @()
    if ($env:MINGW_BIN) { $Candidates += $env:MINGW_BIN }
    $Candidates += @(
        'D:\CLion*\bin\mingw\bin',
        'C:\Program Files\JetBrains\CLion*\bin\mingw\bin',
        'C:\msys64\ucrt64\bin',
        'C:\msys64\mingw64\bin'
    )
    foreach ($pattern in $Candidates) {
        $found = Get-Item -Path $pattern -ErrorAction SilentlyContinue |
                 Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'g++.exe') -ErrorAction SilentlyContinue } |
                 Sort-Object FullName -Descending |
                 Select-Object -First 1
        if ($found) {
            $env:PATH = "$($found.FullName);$env:PATH"
            break
        }
    }
}

cmake -S $ProjectRoot -B $BuildDir -G Ninja -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
cmake --build $BuildDir --config Release --parallel 4
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Copy-Item -LiteralPath (Join-Path $BuildDir 'PadBridge.exe') -Destination (Join-Path $ProjectRoot 'PadBridge.exe') -Force
$LegacyUi = Join-Path $ProjectRoot 'PadBridgeUI.exe'
if (Test-Path -LiteralPath $LegacyUi) {
    Remove-Item -LiteralPath $LegacyUi -Force -ErrorAction SilentlyContinue
}
Write-Host "Build succeeded. Open $(Join-Path $ProjectRoot 'PadBridge.exe')" -ForegroundColor Green
