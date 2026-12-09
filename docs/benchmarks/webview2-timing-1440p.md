# WebView2 capture and bridge timing at 1440p

On the RTX 3080 test system, the original capture interval limited a page drawing 60 updates/s to about 48 distinct captured frames/s. The bridge also showed intermittent stalls. Timing the page, host and pipe separately established where each delay occurred.

All runs below used a 2560×1440 shared texture, 150% scaling, driver 32.0.16.2147 and WebView2 158.0.4370.61. The desktop consumer acknowledged each frame after a completed GPU readback. The checked-in texture reference covers pixel detail, alpha, WebGL and video on this graphics stack. [Quality reference](webview2-1440p-rtx3080-reference.json)

## Verified production results

Three fresh helper sessions each ran all six workloads for 30 measured seconds following three seconds of warmup. Every repetition passed the 46 desktop checks with the original limits. The memory peaks across the three runs were **744.41, 742.05 and 759.67 MiB**, including workload transitions. The table gives the worst p95, highest observed process-private commit and range of visible updates across individual runs. [Per-run results, binary hashes and rejected candidates](webview2-timing-1440p.json)

| Workload | Distinct frames/s | Frame gap p95 | Bridge p95 | Peak private commit |
| --- | ---: | ---: | ---: | ---: |
| Static menu | 0 | — | 0.61 ms | 328.41 MiB |
| One canvas | 60.00 | 25.73 ms | 0.51 ms | 341.41 MiB |
| Animated DOM | 59.87–60.00 | 24.54 ms | 0.90 ms | 392.05 MiB |
| Three canvases | 59.90–60.00 | 27.86 ms | 0.37 ms | 744.41 MiB |
| Menu, 10 Hz HUD and static overlay | 59.83–60.00 | 27.35 ms | 1.26 ms | 759.67 MiB |
| Menu, 30 Hz HUD and static overlay | 58.70–60.00 | 27.30 ms | 0.80 ms | 688.81 MiB |

With three animated views, the host delivered 60.00–74.83 textures/s. Across the entire matrix, the highest phase CPU averaged 47.1% of one logical core and the highest p95 consumer copy/wait was 5.27 ms. Each run preserved the 3840×2160 backing canvas on all three pages, layer order, transparency, one-pixel detail, WebGL and WebGL2 output, WebGPU compute and both H.264 frames. A separate live run passed all 17 lifecycle checks. With all ring slots held, releasing one returned the newest static paint at the requested epoch on the first available slot.

Every one of the **5,072** measured bridge requests received a reply. Six exceeded 8 ms, and the slowest took **58.64 ms** during idle. The highest phase p99 was 7.86 ms. The 8 ms budget applies to phase p95. These measurements verify that budget while preserving visibility into individual stalls. The production qualification ran without per-frame or per-message instrumentation and excludes interrupted sessions.

## Capture cadence

The control requested a 16.667 ms minimum update interval from Windows Graphics Capture (WGC). During its eight-second single-canvas phase the page reported 60 draws each second, but WGC produced only 383 captures. The median and p95 source timestamp gaps were both **20.844 ms**. All 383 frames reached the consumer. The p95 host capture callback took 0.139 ms and publication-to-pipe receipt took 0.043 ms. The source interval accounts for the observed output rate.

The traced 8.333 ms acquisition trial used the same fixture, two-second warmup and inline process-counter sampling. The primary display ran at 3440×1440 and 144 Hz, and the second display at 3840×2160 and 60 Hz. Windows reported a desktop composition interval of about 6.95 ms during the control. Three such ticks match the 20.844 ms gaps measured at the capture source.

| Single canvas | Measured window | WGC source gap, p50 / p95 | Received captures | Distinct frames/s |
| --- | ---: | ---: | ---: | ---: |
| Original 16.667 ms request | 8 s | 20.844 / 20.845 ms | 383 | 47.9 |
| 8.333 ms request, unrestricted publication | 6 s | 13.896 / 27.793 ms | 359 | 59.8 |

With three canvas views the unrestricted trial delivered 74.5 frames/s and 60.2 visibly distinct top-view updates/s. In a 30-second run, limiting the whole composition to 60 publications/s produced a 34.95 ms p95 gap in the 30 Hz mixed HUD. Waking a pending frame at the earliest eligible moment brought that workload to 18.11 ms. Three independently animating canvases still delivered only 41.93 distinct top-view frames/s with a 34.15 ms p95 gap. In that phase WGC supplied 2,489 captures and only 1,799 publications reached the consumer.

The revised host acquires visible damage at up to 120 Hz. It limits texture publication to 60 Hz on average for one presented view and 75 Hz for multiple presented views, allowing one early frame when updates arrive close together. That extra capacity accommodates layers that paint at different times. The host keeps the newest deferred frame in the existing texture and wakes for its first eligible deadline, including when a page has stopped painting. Fully hidden acquisition runs at up to 4 Hz. [Publication policy](../../tools/webview2_host/PublicationCadence.h) · [Capture trace analyzer](../../tools/profiling/summarize_capture.py)

## Bridge outliers

An earlier, uninstrumented 30-second canvas phase recorded **18.55 ms p95**. The consumer pipe reader observed six replies arriving together after a 668 ms gap. The page’s one-second reports dropped to 52, 56, 29 and 44 draws before returning to 60. A repeat with the same helper recorded 0.43 ms p95. Those historical runs have no intermediate timestamps to identify the source of the 668 ms gap. [Historical results](webview2-memory-1440p.md#matched-1440p-results)

In the 30-second-per-phase diagnostic control (`wv2-timing-control-stages`), all 1,692 pings returned. Five exceeded 8 ms. The canvas phase had 1.77 ms p95, but two individual pings took **85.06 and 42.02 ms**. From immediately before the page sent its echo until the WebView2 host callback began, the estimated intervals were **84.57 and 41.51 ms**. The idle phase also showed 28.41 ms in this return path. The native clocks use QPC. The page-to-native conversion used the tightest observed round-trip bracket for the document, with a half-width of 0.0184 ms plus browser timer precision.

During the 84.57 ms interval the same page completed five canvas draws. The host published four WGC captures, spent 0.86 ms inside their callbacks in total, and the consumer acknowledged all four. No inline process-counter sample overlapped. During the 28.41 ms idle delay the page kept receiving animation callbacks and WGC delivered no captures. These samples locate the delay between the page-side send and entry to the WebView2 event handler. They leave open how much time was spent in Edge’s internal IPC and callback scheduling. WebView2 documents asynchronous, ordered delivery from a single page. [WebView2 messaging API](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/javascript/webview)

A separate 30-second-per-workload run of the final helper recorded individual bridge stages, WGC callbacks and the first 40 seconds of Chromium scheduling events. All 1,686 probes returned. The slowest took 4.33 ms. Its worst frame-gap p95 was 28.85 ms and its sampled private-commit peak, including tracing, was 865.25 MiB. The 58.64 ms idle reply in the uninstrumented qualification has no internal timestamps. The trace did not reproduce it, so its cause remains open.

## Measurement and reproduction

In the follow-up, two complete 30-second-per-workload repetitions reached a worst frame-gap p95 of 27.67 ms, bridge p95 of 2.08 ms and sampled peak of 818.28 MiB. Both passed the matched rendering checks. One three-view reply took 69.69 ms during a user-confirmed display wake or switch. The one-second DWM samples changed from 60 to 144 Hz during the same burst, the benchmark went 669 ms between sends, and the three pages reported only 27–29 draws in one second. Five separate idle sessions returned 3,751 probes with a maximum of 1.06 ms. The original 58.64 ms idle reply has no per-hop timestamps, and the display transition could not be repeated with the full trace. The investigation stopped before a third standard repetition.

The benchmark runs CPU, process-memory and PDH counter collection on a worker and timestamps frames on its pipe reader. The job-wide private-commit sampler runs independently at approximately 50 ms. A slow counter query can delay an inline benchmark’s frame acknowledgements. An initial three-view sample in the traced control took 110 ms. The worker isolates this measurement cost; the control also demonstrates a bridge stall while no such sample was running. Current runs count every ping sent during the phase, including replies received after its frame window. Missing replies fail the workload. Ordinary reports include p99, the maximum and the number over the configured p95 limit.

Run the untraced qualification from the repository root in PowerShell 7 on a quiet Windows desktop with Starfield closed. The commands build the WebView2 helper and save each qualification in a timestamped directory. `--every-run` tests the worst repetition for each budgeted metric. [Benchmark setup and reference requirements](../../tools/profiling/backend-bench/README.md)

```powershell
xmake f -y -m releasedbg -a x64 -o build
if ($LASTEXITCODE) { throw 'WebView2 host configuration failed.' }
xmake build osfui-webview2-host
if ($LASTEXITCODE) { throw 'WebView2 host build failed.' }

$runDir = Join-Path 'build' ('timing-qualification-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
$settings = @{
    Backends = @('webview2')
    WebView2Host = (Resolve-Path 'build/windows/x64/releasedbg/osfui_webview2_host.exe').Path
    Heights = @(1440)
    Repetitions = 3
    Seconds = 30
    Warmup = 3
    SampleTransitionMemory = $true
    Quality150 = $true
    GraphicsQuality = $true
    QualityReference = 'docs/benchmarks/webview2-1440p-rtx3080-reference.json'
}
& ./tools/profiling/Compare-Backends.ps1 @settings -OutDir $runDir
& ./tools/profiling/Summarize-Backends.ps1 -RunDir $runDir
python tools/profiling/check_budgets.py --desktop "$runDir/summary.json" --every-run --report "$runDir/budgets.json"
```

For diagnosis, rebuild `osfui-webview2-host` with `--profile_trace=y` (bridge and WGC tracing are compiled out of default builds) and run with matching trace-capable host and consumer binaries. Both traces use the regular workload. `-TraceTiming` records page draws, capture callbacks, pipe receipts, readbacks and acknowledgements. `-TraceBridge` records each probe’s host and page timestamps. The diagnostic fixture also reports page-side `postMessage` return times and Long Tasks when available. Add `-SynchronousProcessSamples` to the same command in a separate directory to compare inline and worker sampling.

```powershell
xmake f -y -m releasedbg -a x64 -o build --profile_trace=y
if ($LASTEXITCODE) { throw 'Traced WebView2 host configuration failed.' }
xmake build osfui-webview2-host
if ($LASTEXITCODE) { throw 'Traced WebView2 host build failed.' }

$settings.Repetitions = 1
& tools/profiling/Compare-Backends.ps1 @settings -TraceTiming -TraceBridge -OutDir build/timing-diagnosis
$run = 'build/timing-diagnosis/webview2-1440p-r1'
python tools/profiling/summarize_capture.py $run --out "$run/capture-summary.json"
python tools/profiling/summarize_bridge.py $run
```
