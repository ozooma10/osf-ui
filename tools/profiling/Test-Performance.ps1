#requires -Version 7.2

<#
.SYNOPSIS
Runs the OSF UI performance budgets and saves the measurements.
.PARAMETER Desktop
Measures both browser backends, including peak private commit across view changes, warmup and steady rendering.
A separate worker samples the benchmark job approximately every 50 ms.
.PARAMETER SampleTransitionMemory
Accepted for compatibility. Desktop runs always collect these samples.
#>
[CmdletBinding()]
param(
    [string] $OutDir,
    [string] $JsonInclude,
    [string] $Budgets = (Join-Path $PSScriptRoot 'budgets.json'),
    [switch] $Desktop,
    [switch] $EveryRun,
    [switch] $SampleTransitionMemory,
    [switch] $Web,
    [string] $WebView2Host,
    [string] $CefHost,
    [int[]] $Heights = @(1080, 1440),
    [ValidateRange(1,100)][int] $Repetitions = 3,
    [ValidateRange(1,3600)][double] $Seconds = 10,
    [ValidateRange(0,3600)][double] $Warmup = 3,
    [string] $GameSummary
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($SampleTransitionMemory -and !$Desktop) { throw '-SampleTransitionMemory requires -Desktop.' }
if ($EveryRun -and !$Desktop) { throw '-EveryRun requires -Desktop.' }
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (!$OutDir) {
    $OutDir = Join-Path $repo ('build/performance/' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
}
$OutDir = [IO.Path]::GetFullPath($OutDir)
if (Test-Path -LiteralPath $OutDir) { throw "Output already exists: $OutDir" }
if (!$JsonInclude) {
    $packages = Join-Path $env:LOCALAPPDATA '.xmake/packages/n/nlohmann_json/v3.11.3'
    $header = Get-ChildItem "$packages/*/include/nlohmann/json.hpp" -Force | Select-Object -First 1
    if (!$header) { throw 'Pass -JsonInclude pointing to the nlohmann_json 3.11.3 include directory.' }
    $JsonInclude = $header.Directory.Parent.FullName
}
$JsonInclude = (Resolve-Path -LiteralPath $JsonInclude).Path
if (Get-Process -Name Starfield -ErrorAction SilentlyContinue) { throw 'Run the isolated benchmarks with Starfield closed.' }
New-Item -ItemType Directory -Path $OutDir | Out-Null
$build = Join-Path $repo 'build/profiling-bench'
& cmake -S $PSScriptRoot -B $build -G 'Visual Studio 18 2026' -A x64 "-DJSON_INCLUDE=$JsonInclude" "-DCACHE_SOURCE=$repo/src/Views/ViewCache.cpp" '-DPROFILE_IDENTITY=OFF'
if ($LASTEXITCODE) { throw 'Could not configure the profiling targets.' }
& cmake --build $build --config Release --parallel 4
if ($LASTEXITCODE) { throw 'Could not build the profiling targets.' }
& ctest --test-dir $build -C Release --output-on-failure
if ($LASTEXITCODE) { throw 'Profiling tests failed.' }
if ($Desktop -and !$WebView2Host) {
    # The user's active xmake profile may select another edition or output directory.
    $hostBuild = Join-Path $build 'webview2'
    $previousConfig = $env:XMAKE_CONFIGDIR
    try {
        $env:XMAKE_CONFIGDIR = Join-Path $hostBuild 'config'
        & xmake f -P $repo -y -m releasedbg -a x64 --ccache=n -o $hostBuild
        if ($LASTEXITCODE) { throw 'Could not configure the WebView2 host.' }
        & xmake build -P $repo osfui-webview2-host
        if ($LASTEXITCODE) { throw 'Could not build the WebView2 host.' }
    } finally {
        $env:XMAKE_CONFIGDIR = $previousConfig
    }
    $WebView2Host = Join-Path $hostBuild 'windows/x64/releasedbg/osfui_webview2_host.exe'
}
if ($Desktop -and !$CefHost) {
    & (Join-Path $repo 'tools/build-cef-host.ps1') -JsonInclude $JsonInclude
    $CefHost = Join-Path $repo 'build/cef-host/runtime/osfui_cef_host.exe'
}
$coreExe = Join-Path $build 'Release/osfui_core_bench.exe'
$worldExe = Join-Path $build 'Release/osfui_world_bench.exe'
$cacheExe = Join-Path $build 'view-cache/Release/osfui_view_cache_bench.exe'
$core = Join-Path $OutDir 'core.json'
$world = Join-Path $OutDir 'world.json'
$cache = Join-Path $OutDir 'cache'
Copy-Item -LiteralPath $Budgets -Destination (Join-Path $OutDir 'budgets.json')
@{
    revision = (& git -C $repo rev-parse HEAD)
    workingTree = @(& git -C $repo status --porcelain --ignore-submodules)
    cpu = @(Get-CimInstance Win32_Processor | Select-Object -ExpandProperty Name)
    machine = $env:COMPUTERNAME
    binaries = @(Get-FileHash -LiteralPath $coreExe,$cacheExe,$worldExe | Select-Object Path,Hash)
} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $OutDir 'metadata.json')
& $coreExe $core
if ($LASTEXITCODE) { throw 'Core benchmark failed.' }
& $worldExe $world
if ($LASTEXITCODE) { throw 'World Screens benchmark failed.' }
& $cacheExe $cache
if ($LASTEXITCODE) { throw "Cache benchmark failed. See $cache" }
$checks = @('--core', $core, '--world', $world, '--cache', (Join-Path $cache 'samples.csv'),
    '--budgets', (Join-Path $OutDir 'budgets.json'), '--report', (Join-Path $OutDir 'budget-report.json'))
if ($Web) {
    $webResult = Join-Path $OutDir 'web.json'
    & node (Join-Path $PSScriptRoot 'web-bench.mjs') $webResult
    $checks += '--web', $webResult
}
if ($Desktop) {
    $comparison = Join-Path $OutDir 'desktop'
    $settings = @{ OutDir=$comparison; JsonInclude=$JsonInclude; Heights=$Heights; Repetitions=$Repetitions; Budgets=(Join-Path $OutDir 'budgets.json')
        Seconds=$Seconds; Warmup=$Warmup; WebView2Host=$WebView2Host; CefHost=$CefHost; SampleTransitionMemory=$true }
    try {
        & (Join-Path $PSScriptRoot 'Compare-Backends.ps1') @settings
        & (Join-Path $PSScriptRoot 'Summarize-Backends.ps1') -RunDir $comparison
    } catch {
        # The checker will mark the missing summary invalid and still report completed scopes.
        Write-Warning $_.Exception.Message
    }
    $checks += '--desktop', (Join-Path $comparison 'summary.json')
    if ($EveryRun) { $checks += '--every-run' }
}
if ($GameSummary) { $checks += '--game', $GameSummary }
Write-Host "Performance evidence: $OutDir"
& python (Join-Path $PSScriptRoot 'check_budgets.py') @checks
exit $LASTEXITCODE
