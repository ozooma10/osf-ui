<# Compile one Papyrus script with the Creation Kit compiler. Defaults build OSFUI.pex (or OSFUIWorldScreens.pex
with -WorldScreens) into build\papyrus; test harnesses pass -Script/-Source/-Output, -ExtraImports, and -Force. #>
[CmdletBinding()]
param(
    [string]$Compiler = $env:PAPYRUS_COMPILER,
    [string]$Imports = $env:PAPYRUS_IMPORTS,
    [switch]$WorldScreens,
    [string]$Script,
    [string]$Source,
    [string[]]$ExtraImports = @(),
    [string]$Output,
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
if (-not $Compiler) {
    $Compiler = 'C:\Program Files (x86)\Steam\steamapps\common\Starfield\Tools\Papyrus Compiler\PapyrusCompiler.exe'
}
if (-not $Imports) { $Imports = 'C:\Modding\Starfield\PapyrusSource' }
if ($WorldScreens) {
    if (-not $Source) { $Source = Join-Path $repoRoot 'extensions\world-screens\data\Scripts\Source' }
    if (-not $Script) { $Script = 'OSFUIWorldScreens' }
}
if (-not $Source) { $Source = Join-Path $repoRoot 'data\Scripts\Source' }
if (-not $Script) { $Script = 'OSFUI' }
if (-not $Output) { $Output = Join-Path $repoRoot 'build\papyrus' }
$Script = [IO.Path]::GetFileNameWithoutExtension($Script)
$flags = Join-Path $Imports 'Starfield_Papyrus_Flags.flg'
if (-not (Test-Path -LiteralPath $Compiler -PathType Leaf) -or
    -not (Test-Path -LiteralPath $flags -PathType Leaf)) {
    throw 'Papyrus compiler or vanilla imports missing. Set PAPYRUS_COMPILER and PAPYRUS_IMPORTS, or pass -Compiler and -Imports.'
}
New-Item -ItemType Directory -Force -Path $Output | Out-Null
$pex = Join-Path $Output "$Script.pex"
$newest = Get-ChildItem -LiteralPath $Source -Filter '*.psc' | Measure-Object LastWriteTimeUtc -Maximum
if (-not $Force -and (Test-Path -LiteralPath $pex) -and (Get-Item -LiteralPath $pex).LastWriteTimeUtc -ge $newest.Maximum) { return }
Push-Location $Source
try {
    # A failed compiler must not leave an older PEX that looks current.
    if (Test-Path -LiteralPath $pex) { Remove-Item -LiteralPath $pex -Force }
    $importPath = (@($Source) + $ExtraImports + @($Imports)) -join ';'
    & $Compiler "$Script.psc" "-i=$importPath" "-o=$Output" "-f=$flags"
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $pex)) {
        throw "$Script Papyrus compilation failed."
    }
} finally {
    Pop-Location
}
