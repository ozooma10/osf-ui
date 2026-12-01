[CmdletBinding()]
param()
$ErrorActionPreference='Stop'
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$mods=$env:XSE_SF_MODS_PATH; $game=$env:XSE_SF_GAME_PATH
try {
    $env:XSE_SF_MODS_PATH=$null; $env:XSE_SF_GAME_PATH=$null
    Push-Location $repo
    try { & xmake build osfui-game-consumer; if($LASTEXITCODE){throw 'Consumer build failed.'} } finally { Pop-Location }
    & (Join-Path $repo 'tools\build-papyrus.ps1') -Script 'OSFUIBackendPapyrus' -Source $PSScriptRoot -ExtraImports "$repo\data\Scripts\Source" -Force
} finally { $env:XSE_SF_MODS_PATH=$mods; $env:XSE_SF_GAME_PATH=$game }
