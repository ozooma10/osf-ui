<# Runs isolated desktop helpers. Never launches Starfield or edits player settings. #>
[CmdletBinding()]
param(
    [ValidateRange(1,100)][int]$Repetitions = 3,
    [ValidateRange(1,3600)][double]$Seconds = 10,
    [ValidateRange(0,3600)][double]$Warmup = 3,
    [int[]]$Heights = @(1080, 1440),
    [string]$JsonInclude,
    [string]$OutDir,
    [switch]$SkipBuild,
    [switch]$Lifecycle,
    [switch]$ColdOpen,
    [switch]$SampleTransitionMemory,
    [switch]$TraceBridge,
    [switch]$BridgeIdleOnly,
    [switch]$TraceTiming,
    [switch]$SynchronousProcessSamples,
    [string]$BenchExecutable,
    [switch]$Quality150,
    [switch]$QualityOnly,
    [switch]$GraphicsQuality,
    [string]$QualityReference,
    [string]$CefHost,
    [string]$WebView2Host,
    [string[]]$Backends = @('webview2', 'cef'),
    [string]$Budgets = (Join-Path $PSScriptRoot 'budgets.json')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$bridgeThreshold = [double](Get-Content -LiteralPath $Budgets -Raw | ConvertFrom-Json).desktop.bridge_rtt_p95_ms
if (![double]::IsFinite($bridgeThreshold) -or $bridgeThreshold -lt 0) { throw 'Invalid bridge_rtt_p95_ms budget.' }
if ($BridgeIdleOnly) { $TraceBridge = $true }
if ($TraceBridge) {
    if (-not $PSBoundParameters.ContainsKey('Backends')) { $Backends = @('webview2') }
    if ($Backends.Count -ne 1 -or $Backends[0] -ne 'webview2' -or $Lifecycle -or $ColdOpen -or $QualityOnly) {
        throw '-TraceBridge requires the standard WebView2 workload phases.'
    }
}
if ($SampleTransitionMemory -and ($ColdOpen -or $Lifecycle -or $QualityOnly)) {
    throw '-SampleTransitionMemory requires the standard desktop workload phases.'
}
if ($QualityOnly -or $QualityReference -or $GraphicsQuality) { $Quality150 = $true }
if ($Quality150) {
    if (-not $PSBoundParameters.ContainsKey('Heights')) { $Heights = @(1440) }
    if (-not $PSBoundParameters.ContainsKey('Backends')) { $Backends = @('webview2') }
    if ($Heights.Count -ne 1 -or $Heights[0] -ne 1440 -or $Lifecycle -or $ColdOpen) {
        throw 'Matched 150% quality requires the 1440p standard fixture or -QualityOnly.'
    }
    if ($QualityReference) { $QualityReference = (Resolve-Path -LiteralPath $QualityReference).Path }
}
function RunningGame { @(Get-Process -Name Starfield -ErrorAction SilentlyContinue | Select-Object Id,StartTime) }
if (@(RunningGame).Count) { throw 'Close Starfield normally before this isolated desktop comparison.' }
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if (-not $OutDir) { $OutDir = Join-Path $repo ('build\backend-comparison\' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
$OutDir = [IO.Path]::GetFullPath($OutDir)
if (Test-Path -LiteralPath $OutDir) { throw 'Choose a new output directory to preserve previous measurements.' }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
if ($BenchExecutable) {
    $BenchExecutable = (Resolve-Path -LiteralPath $BenchExecutable).Path
    $SkipBuild = $true
}
if (-not $SkipBuild -and -not $JsonInclude) {
    $packageRoot = Join-Path $env:LOCALAPPDATA '.xmake\packages\n\nlohmann_json\v3.11.3'
    $match = Get-ChildItem -Path "$packageRoot\*\include\nlohmann\json.hpp" -Force | Select-Object -First 1
    if (-not $match) { throw 'Pass -JsonInclude with the nlohmann_json 3.11.3 include directory.' }
    $JsonInclude = Split-Path (Split-Path $match.FullName -Parent) -Parent
}
$build = Join-Path $repo 'build\backend-bench'
if (-not $SkipBuild) {
    & cmake -S (Join-Path $PSScriptRoot 'backend-bench') -B $build -G 'Visual Studio 18 2026' -A x64 "-DJSON_INCLUDE=$JsonInclude" *> (Join-Path $OutDir 'configure.log')
    if ($LASTEXITCODE) { throw 'Benchmark configure failed; see configure.log.' }
    & cmake --build $build --config Release --parallel 4 *> (Join-Path $OutDir 'build.log')
    if ($LASTEXITCODE) { throw 'Benchmark build failed; see build.log.' }
}
$exe = Join-Path $build 'Release\osfui_backend_bench.exe'
if ($BenchExecutable) { $exe = $BenchExecutable }
$hosts = @{
    webview2 = Join-Path $repo 'build\windows\x64\releasedbg\osfui_webview2_host.exe'
    cef = Join-Path $repo 'build\cef-host\runtime\osfui_cef_host.exe'
}
if ($CefHost) { $hosts.cef = [IO.Path]::GetFullPath($CefHost) }
if ($WebView2Host) { $hosts.webview2 = [IO.Path]::GetFullPath($WebView2Host) }
$assets = Join-Path $OutDir 'views'
foreach ($view in 'main', 'second', 'third') {
    $destination = Join-Path $assets "bench\$view"
    New-Item -ItemType Directory -Path $destination -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'backend-bench\view.html') -Destination (Join-Path $destination 'index.html')
}
$metadata = [ordered]@{
    started = (Get-Date).ToString('o'); repetitions = $Repetitions; measureSeconds = $Seconds; warmupSeconds = $Warmup
    heights = $Heights; backends = $Backends; lifecycle = [bool]$Lifecycle; coldOpen = [bool]$ColdOpen; requireStarfieldClosed = $true; commit = (& git -C $repo rev-parse HEAD)
    quality150 = [bool]$Quality150; qualityOnly = [bool]$QualityOnly; qualityReference = $QualityReference
    sampleTransitionMemory = [bool]$SampleTransitionMemory
    traceBridge = [bool]$TraceBridge
    bridgeIdleOnly = [bool]$BridgeIdleOnly
    bridgeRttThresholdMs = $bridgeThreshold
    traceTiming = [bool]$TraceTiming
    synchronousProcessSamples = [bool]$SynchronousProcessSamples
    benchExecutable = $exe
    graphicsQuality = [bool]$GraphicsQuality
    sourceDirty = [bool](& git -C $repo status --porcelain --ignore-submodules)
    hosts = $hosts; cefHostOverride = [bool]$CefHost; webview2HostOverride = [bool]$WebView2Host
    sourceHashScope = 'Source hashes describe the checkout. Binary hashes identify the helpers actually measured, including overrides.'
    cpu = @(Get-CimInstance Win32_Processor | Select-Object Name,NumberOfCores,NumberOfLogicalProcessors)
    gpu = @(Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion,CurrentHorizontalResolution,CurrentVerticalResolution,CurrentRefreshRate)
    os = Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber
    hashes = @()
}
$payload = @(foreach ($backend in $Backends) { $hosts[$backend] })
if ('cef' -in $Backends) {
    $cefDir = Split-Path $hosts.cef -Parent
    $payload += (Join-Path $cefDir 'osfui_cef_host.dll'), (Join-Path $cefDir 'libcef.dll')
}
foreach ($file in $payload + @($exe, (Join-Path $PSScriptRoot 'backend-bench\view.html'), (Join-Path $PSScriptRoot 'backend-bench\main.cpp'), (Join-Path $repo 'tools\cef_host\Host.cpp'), (Join-Path $repo 'tools\cef_host\Graphics.cpp'), (Join-Path $repo 'tools\cef_host\FrameTimer.h'))) {
    $metadata.hashes += Get-FileHash -LiteralPath $file -Algorithm SHA256 | Select-Object Path,Hash
}
foreach ($header in 'PaintDamage.h','FrameSchedule.h','RevealState.h','HostComposition.inl') {
    $metadata.hashes += Get-FileHash -LiteralPath (Join-Path $repo "tools\cef_host\$header") -Algorithm SHA256 | Select-Object Path,Hash
}
if ('webview2' -in $Backends) {
    foreach ($source in 'CompositionPolicy.h','CaptureTiming.h','CaptureVisibility.h','PublicationCadence.h','HostApp.cpp','HostCapture.inl','HostGraphics.inl','ViewController.inl','ViewPresentation.inl','GameMessages.inl') {
        $metadata.hashes += Get-FileHash -LiteralPath (Join-Path $repo "tools\webview2_host\$source") -Algorithm SHA256 | Select-Object Path,Hash
    }
    if ($TraceTiming) {
        foreach ($file in '..\webview2_host\CaptureTrace.h','summarize_capture.py') {
            $metadata.hashes += Get-FileHash -LiteralPath (Join-Path $PSScriptRoot $file) -Algorithm SHA256 | Select-Object Path,Hash
        }
    }
}
foreach ($file in 'Marker.h','Processes.h','PhaseSampler.h','PhasePings.h','JobProcesses.h') {
    $metadata.hashes += Get-FileHash -LiteralPath (Join-Path $PSScriptRoot "backend-bench\$file") -Algorithm SHA256 | Select-Object Path,Hash
}
if ($SampleTransitionMemory) {
    $metadata.hashes += Get-FileHash -LiteralPath (Join-Path $PSScriptRoot 'backend-bench\TransitionMemory.h') -Algorithm SHA256 | Select-Object Path,Hash
}
if ($TraceBridge) {
    foreach ($file in 'backend-bench\BridgeTiming.h','..\webview2_host\BridgeTrace.h','summarize_bridge.py') {
        $metadata.hashes += Get-FileHash -LiteralPath (Join-Path $PSScriptRoot $file) | Select-Object Path,Hash
    }
}
if ($Quality150) {
    foreach ($file in 'Quality.h','QualityChecks.h') { $metadata.hashes += Get-FileHash -LiteralPath (Join-Path $PSScriptRoot "backend-bench\$file") | Select-Object Path,Hash }
    if ($QualityReference) { $metadata.hashes += Get-FileHash -LiteralPath $QualityReference | Select-Object Path,Hash }
}
if ($GraphicsQuality) {
    $graphicsFixture = Join-Path $PSScriptRoot 'backend-bench\graphics.html'
    Copy-Item -LiteralPath $graphicsFixture -Destination (Join-Path $assets 'bench\main\graphics.html')
    $metadata.hashes += Get-FileHash -LiteralPath $graphicsFixture | Select-Object Path,Hash
}
$metadata | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $OutDir 'metadata.json') -Encoding utf8
foreach ($height in $Heights) {
    $width = [int]($height * 16 / 9)
    for ($repeat = 1; $repeat -le $Repetitions; $repeat++) {
        $order = @($Backends)
        if ($repeat % 2 -eq 0) { [array]::Reverse($order) }
        foreach ($backend in $order) {
            if (-not $hosts.ContainsKey($backend)) { throw "Unknown backend: $backend" }
            if (@(RunningGame).Count) { throw 'Starfield started; close it normally and use a new comparison directory.' }
            $name = "$backend-${height}p-r$repeat"
            $run = Join-Path $OutDir $name
            New-Item -ItemType Directory -Path $run | Out-Null
            $profile = Join-Path $OutDir "profiles\$name"
            Write-Host "Running $name ($Seconds seconds per workload)"
            $arguments = @('--backend', $backend, '--host', ('"' + $hosts[$backend] + '"'), '--out', ('"' + $run + '"'), '--views', ('"' + $assets + '"'), '--profile', ('"' + $profile + '"'), '--width', $width, '--height', $height, '--seconds', $Seconds, '--warmup', $Warmup)
            $arguments += @('--bridge-threshold-ms', $bridgeThreshold.ToString('R', [cultureinfo]::InvariantCulture))
            if ($Lifecycle) { $arguments += @('--lifecycle', 'true') }
            if ($TraceTiming) { $arguments += @('--trace-timing', 'true') }
            if ($SynchronousProcessSamples) { $arguments += @('--synchronous-process-samples', 'true') }
            if ($ColdOpen) { $arguments += @('--cold-open', 'true') }
            if ($SampleTransitionMemory) { $arguments += @('--sample-transition-memory', 'true') }
            if ($TraceBridge) { $arguments += @('--trace-bridge', 'true') }
            if ($BridgeIdleOnly) { $arguments += @('--bridge-idle-only', 'true') }
            if ($Quality150) { $arguments += @('--quality-150', 'true') }
            if ($QualityOnly) { $arguments += @('--quality-only', 'true') }
            if ($GraphicsQuality) { $arguments += @('--graphics-quality', 'true') }
            if ($QualityReference) { $arguments += @('--quality-reference', ('"' + $QualityReference + '"')) }
            $process = Start-Process -FilePath $exe -ArgumentList $arguments -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $run 'stdout.log') -RedirectStandardError (Join-Path $run 'stderr.log')
            $wait = [Diagnostics.Stopwatch]::StartNew()
            $contendingGames = @{}
            do {
                $exited = $process.WaitForExit(1000)
                foreach ($gameProcess in @(RunningGame)) { $contendingGames[$gameProcess.Id] = $gameProcess }
                if (-not $exited -and $wait.Elapsed.TotalSeconds -gt (240 + 6 * ($Seconds + $Warmup))) { $process.Kill(); throw "Benchmark consumer exceeded timeout: $name" }
            } while (-not $exited)
            Get-Content -LiteralPath (Join-Path $run 'stdout.log')
            if ($contendingGames.Count) {
                @{ reason='Starfield ran during this isolated comparison; performance results are invalid.'; processes=@($contendingGames.Values) } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $run 'contention.json') -Encoding utf8
                throw "Starfield ran during $name. Evidence retained; close the game normally and use a new comparison directory."
            }
            if ($process.ExitCode -ne 0) { Get-Content -LiteralPath (Join-Path $run 'stderr.log'); throw "Benchmark failed: $name. Evidence retained in $run" }
            if ($TraceBridge) {
                if ($BridgeIdleOnly) {
                    $idleResult = Get-Content -LiteralPath (Join-Path $run 'result.json') -Raw | ConvertFrom-Json
                    if ($idleResult.phases.Count -ne 1 -or $idleResult.phases[0].name -ne 'idle') { throw "Missing isolated idle workload in $run" }
                }
                & python (Join-Path $PSScriptRoot 'summarize_bridge.py') $run
                if ($LASTEXITCODE) { throw "Bridge trace analysis failed. Evidence retained in $run" }
            }
            if ($TraceTiming -or $SynchronousProcessSamples) {
                $timed = Get-Content -Raw -LiteralPath (Join-Path $run 'result.json') | ConvertFrom-Json -AsHashtable
                $sampling = if ($SynchronousProcessSamples) { 'inline' } else { 'worker' }
                if (!$timed.phases.Count -or @($timed.phases | Where-Object {
                    $_.process_sampling -ne $sampling -or ($TraceTiming -and (!$_.timing_file -or !(Test-Path -LiteralPath (Join-Path $run $_.timing_file))))
                }).Count) { throw "Missing requested timing evidence in $run." }
            }
            if ($SampleTransitionMemory) {
                $traceResult = Get-Content -Raw -LiteralPath (Join-Path $run 'result.json') | ConvertFrom-Json -AsHashtable
                if (!$traceResult.phases.Count -or @($traceResult.phases | Where-Object { !$_.transition_memory.peaks.steady }).Count) {
                    throw "Missing transition memory samples. Rebuild the benchmark. Evidence retained in $run"
                }
            }
            if ($Quality150) {
                $qualityResult = Get-Content -Raw -LiteralPath (Join-Path $run 'result.json') | ConvertFrom-Json -AsHashtable
                if ($qualityResult.quality.verified -ne $true -or ($QualityReference -and -not $qualityResult.quality.reference)) {
                    throw "Consumer did not verify the requested 150% quality check. Rebuild the benchmark. Evidence retained in $run"
                }
                if ($GraphicsQuality -and $qualityResult.quality.graphics.verified -ne $true) {
                    throw "Consumer omitted the requested graphics quality check. Rebuild the benchmark. Evidence retained in $run"
                }
            }
        }
    }
}
Write-Host "Comparison complete: $OutDir"
