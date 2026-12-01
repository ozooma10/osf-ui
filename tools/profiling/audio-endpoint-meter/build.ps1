[CmdletBinding()]
param([string]$Generator = 'Visual Studio 18 2026', [string]$JsonInclude)
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))
$build = Join-Path $repo 'build/audio-endpoint-meter'
if (-not $JsonInclude) {
    # Reuse the nlohmann_json package xmake installs for the main build.
    $packages = Join-Path $env:LOCALAPPDATA '.xmake\packages\n\nlohmann_json\v3.11.3'
    $match = Get-ChildItem -Path "$packages\*\include\nlohmann\json.hpp" -Force -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $match) { throw 'Pass -JsonInclude with the nlohmann_json 3.11.3 include directory, or run xmake once.' }
    $JsonInclude = Split-Path (Split-Path $match.FullName -Parent) -Parent
}
$json = $JsonInclude
$inputs = @('main.cpp','CMakeLists.txt','AudioMeter.cpp','AudioMeter.h' |
    ForEach-Object { [IO.Path]::GetFullPath((Join-Path $PSScriptRoot $_)) })
function Get-InputHashes {
    @($inputs | ForEach-Object { [pscustomobject]@{path=$_;sha256=(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash} })
}
$before = Get-InputHashes
& cmake -S $PSScriptRoot -B $build -G $Generator -A x64 "-DJSON_INCLUDE=$json"
if ($LASTEXITCODE) { throw 'Endpoint meter configuration failed.' }
& cmake --build $build --config Release --parallel 2
if ($LASTEXITCODE) { throw 'Endpoint meter build failed.' }
$after = Get-InputHashes
if (($before | ConvertTo-Json -Compress) -ne ($after | ConvertTo-Json -Compress)) { throw 'Sources changed during build. Rebuild.' }
$binary = Join-Path $build 'Release/osfui_audio_endpoint_meter.exe'
[pscustomobject]@{builtAtUtc=[DateTime]::UtcNow.ToString('o');sources=$after;
    binarySha256=(Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash} |
    ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $build 'build-inputs.json') -Encoding utf8
Write-Host "Endpoint meter: $binary"
