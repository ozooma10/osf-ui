<# Build and stage the optional extension locally. Never deploys or publishes. #>
[CmdletBinding()]
param([string]$OutDir, [switch]$IncludePdb)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = [IO.Path]::GetFullPath((Split-Path $PSScriptRoot -Parent))
if (-not $OutDir) { $OutDir = Join-Path $repo 'dist' }
$OutDir = [IO.Path]::GetFullPath($OutDir)
. (Join-Path $PSScriptRoot 'package-common.ps1')
# Unique staging preserves prior packages and cannot inherit stale core files.
$stage = Join-Path $repo ('build/package/world-screens-' + [Guid]::NewGuid().ToString('N'))
$data = Join-Path $stage 'Data'
$mods = $env:XSE_SF_MODS_PATH
$game = $env:XSE_SF_GAME_PATH
try {
    $env:XSE_SF_MODS_PATH = $null
    $env:XSE_SF_GAME_PATH = $null
    Push-Location $repo
    try {
        xmake build -P $repo -F (Join-Path $repo 'xmake.lua') -y -j4 'OSF UI - World Screens'
        if ($LASTEXITCODE) { throw 'World Screens build failed' }
        New-Item -ItemType Directory -Path $data -Force | Out-Null
        xmake install -P $repo -F (Join-Path $repo 'xmake.lua') -o $data 'OSF UI - World Screens'
        if ($LASTEXITCODE) { throw 'World Screens staging failed' }
        if (-not $IncludePdb) {
            $pdb = Join-Path $data 'SFSE/Plugins/OSFUIWorldScreens.pdb'
            if (Test-Path -LiteralPath $pdb) { Remove-Item -LiteralPath $pdb }
        }
        & (Join-Path $repo 'tests/package/test-world-screens-package.ps1') -DataRoot $data
        $files = Get-FileManifest $data
        New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
        $archive = Join-Path $OutDir ('OSF-UI-World-Screens-v0.1.0-dev-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.zip')
        New-VerifiedArchive $data $archive $files
        $null = Write-ArchiveRecords $archive $repo ([ordered]@{ version = '0.1.0-dev'; coreRequirement = 'matching source revision; surfaces ABI 1.3'; sourceCommit = (& git -C $repo rev-parse HEAD) }) $files
        Write-Host "Verified local archive: $archive"
        Write-Host "Staging: $data"
    } finally { Pop-Location }
} finally {
    $env:XSE_SF_MODS_PATH = $mods
    $env:XSE_SF_GAME_PATH = $game
}
