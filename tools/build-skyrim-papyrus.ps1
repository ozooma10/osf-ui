[CmdletBinding()]
param([string]$Compiler = $env:CAPRICA_EXE, [string]$Destination)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
if (!$Compiler) { $Compiler = Join-Path $root 'external/caprica/Caprica.exe' }
if (!(Test-Path -LiteralPath $Compiler -PathType Leaf)) {
    throw 'Install Caprica 0.3.0 into external/caprica or set CAPRICA_EXE. See docs/skyrim.md.'
}
$Compiler = (Resolve-Path -LiteralPath $Compiler).Path
$src = Get-Content -Raw -LiteralPath (Join-Path $root 'data/Skyrim/Scripts/Source/OSKUI.psc')
$out = Join-Path $root 'build/skyrim-scripts'
New-Item -ItemType Directory -Force -Path $out | Out-Null
# CommonLib can start install while the build hook is still staging.
$mutex = [Threading.Mutex]::new($false, 'Local\OSKUI-Skyrim-Papyrus')
Push-Location $out
try {
    try { $locked = $mutex.WaitOne(60000) } catch [Threading.AbandonedMutexException] { $locked = $true }
    if (!$locked) { throw 'Timed out waiting for the Skyrim script compiler' }
    # Caprica requires Native on the declaring script. Keep the CK source unchanged.
    $src.Replace('ScriptName OSKUI Hidden', 'ScriptName OSKUI Hidden Native') |
        Set-Content -Encoding utf8NoBOM -LiteralPath OSKUI.psc
    if (Test-Path -LiteralPath OSKUI.pex) { Remove-Item -LiteralPath OSKUI.pex }
    & $Compiler --game=skyrim --ignorecwd --import "$PSScriptRoot/skyrim/imports" --flags "$PSScriptRoot/skyrim/OSKUI.flg" OSKUI.psc
    if ($LASTEXITCODE) { throw "Caprica failed ($LASTEXITCODE)" }

    $bytes = [IO.File]::ReadAllBytes((Join-Path $out 'OSKUI.pex'))
    if ([BitConverter]::ToString($bytes, 0, 8) -ne 'FA-57-C0-DE-03-02-00-01') { throw 'Invalid Skyrim PEX header' }
    $binary = [Text.Encoding]::ASCII.GetString($bytes)
    $cpp = Get-Content -Raw -LiteralPath (Join-Path $root 'src/Skyrim/API/PapyrusApi.cpp')
    $registered = [regex]::Matches($cpp, 'RegisterFunction\("(\w+)"') | ForEach-Object { $_.Groups[1].Value }
    $declared = [regex]::Matches($src, '(?im)^\w+\s+Function\s+(\w+)\(') | ForEach-Object { $_.Groups[1].Value }
    if (!$registered -or !$declared -or (Compare-Object $registered $declared)) {
        throw 'OSKUI native registrations and script declarations differ'
    }
    foreach ($name in $declared) {
        if (!$binary.Contains($name)) { throw "Missing compiled native $name" }
    }
    if ($Destination) { Copy-Item -LiteralPath OSKUI.pex -Destination $Destination -Force }
} finally {
    if ($locked) { $mutex.ReleaseMutex() }
    $mutex.Dispose()
    Pop-Location
}
