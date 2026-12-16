param([string]$OutputDirectory = (Split-Path $PSScriptRoot))
$ErrorActionPreference='Stop'
$bin='D:\CLion 2026.1.2\bin\mingw\bin'
if(!(Test-Path -LiteralPath "$bin\g++.exe")){$bin=Split-Path (Get-Command g++.exe -CommandType Application).Source}
$oldPath=$env:Path
try {
    $env:Path=$bin+';'+$oldPath
    $out=Join-Path $OutputDirectory 'PadBridgeUI.exe'
    $resources=@()
    if(Test-Path -LiteralPath "$PSScriptRoot\panel.ico"){
        $res=Join-Path $OutputDirectory 'ui\panel.res'
        if(!(Test-Path -LiteralPath (Split-Path $res))){[void](New-Item -Path (Split-Path $res) -ItemType Directory)}
        & "$bin\windres.exe" -I $PSScriptRoot "$PSScriptRoot\app.rc" -O coff -o $res
        if($LASTEXITCODE){throw "Resource build failed"}
        $resources=@($res)
    }
    & "$bin\g++.exe" "$PSScriptRoot\main.cpp" @resources -o $out -O2 -s -static -std=c++17 -finput-charset=UTF-8 -municode -mwindows -Wall -Wextra -Wno-missing-field-initializers '-Wl,--nxcompat,--dynamicbase' -lgdiplus -lgdi32 -luser32 -lshell32 -ldwmapi -lole32 -luuid
    if($LASTEXITCODE){throw "Compilation failed ($LASTEXITCODE)"}
    Get-Item -LiteralPath $out | Select-Object FullName,Length
} finally {$env:Path=$oldPath}
