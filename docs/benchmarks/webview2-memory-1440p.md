# WebView2 multi-view memory at 1440p

**The revised helper peaked at 803.50 MiB across nine 1440p runs**, leaving 96.50 MiB under the existing 900 MiB budget. The worst original run reached 963.68 MiB. Both peaks occurred just after switching from three animated canvases to a menu with a 10 Hz HUD and a static overlay. The runs used three fresh profiles per duration, with four, ten and thirty seconds of measurement per workload.

On a matched NVIDIA adapter with stable WebView2 158, OSF UI requests Skia's Ganesh GPU renderer and lets Windows DirectComposition present the outer browser composition layer on eligible frames. The helper keeps three Windows Graphics Capture buffers, four shared BGRA textures, and the existing presentation cadence. The two Chromium switches are specific to this runtime family. Microsoft discourages shipping browser flags because Evergreen can change them. Other runtime majors and unmatched adapters use their existing rendering defaults. [Host policy](../../tools/webview2_host/CompositionPolicy.h) · [Microsoft's guidance on browser flags](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/webview-features-flags)

## Where the memory goes

The test machine used a Ryzen 9 5900X, RTX 3080, NVIDIA driver 32.0.16.2147 and WebView2 158.0.4370.61. At 150% desktop scale the final texture and each page's CSS viewport were 2560×1440. The fixture allocated 3840×2160 backing pixels for **each** of the three scene canvases. One full BGRA backing costs 31.64 MiB. During an original mixed-HUD transition at 963.68 MiB the Chromium GPU process held 712.8 MiB of private commit and the native host held 69.4 MiB. The budget covers private committed bytes across the entire helper job.

A separate detailed Chromium memory dump during three animated canvas views found 539.79 MiB of GPU shared images. Nine full-size backings accounted for 284.77 MiB, and 32 raster tiles accounted for 255 MiB. Some of the same resources also appear under the Dawn and compositor allocators. Memory dumps describe allocations and ownership. The Windows private-commit budget comes from separate, untraced runs.

On eligible frames, Chromium's partial-delegation path can give Windows the web-content render pass and skip allocating or drawing a redundant outer root pass. Chromium can fall back on individual frames. In a paired dump, partial delegation alone reduced compositor resource records from 18 to 6 (190.56 to 94.93 MiB) and Dawn's tile-sized texture records from 32 to 20. Both traces still contained 47 shared-image records, including all nine full-frame-sized images. These snapshots establish which resources were in use at the time of capture. The sustained benchmark determines whether the process tree stays within budget. [Chromium's Windows overlay processor](https://github.com/chromium/chromium/blob/158.0.8127.109/components/viz/service/display/overlay_processor_win.cc) · [Chromium's root render-pass allocation](https://github.com/chromium/chromium/blob/158.0.8127.109/components/viz/service/display/direct_renderer.cc)

The final helper's GPU diagnostics confirmed **GaneshGL**. Hardware rasterization, GPU compositing, WebGL and WebGPU were all enabled. Its three-view dump retained the same shared-image inventory and 94.93 MiB of compositor resources as partial delegation alone. The GPU process no longer reported a Dawn raster-resource table, and its reported Skia GPU resources fell from 53.32 MiB to 0.77 MiB. Chromium's allocator labels depend on the backend, so the independently measured Windows process peaks below quantify the actual private-commit saving. [Allocation counts and feature status](webview2-memory-1440p.json)

## Matched 1440p results

These runs used the same consumer, fixtures, GPU and display scale. Each helper ran three fresh profiles with three seconds of warmup and ten seconds of measurement per workload. Memory is the **highest** observed whole-job private commit across repetitions, including the transition into that phase. Frame rate and p95 gap are medians across the three repetitions and count visibly distinct frames in the captured texture. [Per-run measurements and binary hashes](webview2-memory-1440p.json)

| Workload | Original peak | Revised peak | Original → revised distinct FPS | Original → revised p95 frame gap |
| --- | ---: | ---: | ---: | ---: |
| Three animated canvases | 875.43 MiB | 751.57 MiB | 60.39 → 60.19 | 17.03 → 17.28 ms |
| Menu, 10 Hz HUD and static overlay | 808.46 MiB | 692.38 MiB | 59.99 → 59.99 | 17.09 → 17.43 ms |
| Menu, 30 Hz HUD and static overlay | 802.34 MiB | 685.77 MiB | 59.94 → 60.00 | 17.28 → 17.53 ms |

The original helper passed this ten-second batch but exceeded 900 MiB in two short runs during the switch to the 10 Hz mixed HUD (963.68 and 943.93 MiB). In three four-second runs with one second of warmup, the revised helper peaked at **803.50 MiB** in the same transition. At the respective peaks, the GPU process fell from 712.8 to 552.0 MiB while the native OSF host used 69.4 and 69.2 MiB.

The intermediate build with partial delegation alone passed three short runs, then exceeded the ceiling in the third ten-second run, at 963.15 MiB with three canvases. Those failures are included in the measurements. The combined change passed all 46 desktop checks in both the short and matched ten-second batches, including CPU, capture pacing, bridge latency, HUD update rates, startup and shutdown.

During the first thirty-second-per-workload run, the revised helper peaked at 773.68 MiB. Three-canvas delivery reached a 34.70 ms p95 gap (limit 33.34 ms), and the single-canvas bridge reached an 18.55 ms p95 round trip (limit 8 ms). The pipe reader observed six echo replies arrive together after a 668 ms gap. An original-host control under the same longer protocol also missed a pacing limit, reaching 35.25 ms p95 in the 30 Hz mixed HUD. Its animated phases delivered 44–50 distinct frames/s. The two subsequent revised-helper runs peaked at 743.45 and 750.84 MiB. Their budget report passed all 46 checks, and the three-canvas p95 gaps were 21.15 and 22.12 ms. The available timestamps do not isolate the intermittent timing misses to a particular Windows or Chromium component.

At 1080p, the final helper passed all 46 checks across three repetitions. The highest three-canvas peak was 566.78 MiB. It also passed all 15 separate 1440p lifecycle checks, including resizing a backpressured capture ring, reordering transparent views and restoring hidden layers. The desktop consumer exercises the live helper, Windows compositor and GPU texture transport outside the game.

The follow-up investigation measured capture cadence and individual bridge replies, then repeated the longer workloads against the same memory and timing budgets. [1440p frame pacing and bridge measurements](webview2-timing-1440p.md)

## Rendering quality

Each 1440p comparison verifies the actual canvas dimensions and drawing transforms on all three pages. It reads the composed WGC texture to check layer order, premultiplied alpha, transparent areas and alternating one-pixel detail. Additional readbacks check a curved canvas edge, small text, a scaled PNG, a visible WebGL shader and two visibly different frames of a playing H.264 video. The test also draws and reads back from WebGL2 and verifies a four-value WebGPU compute result.

Against the original captured pixels, the scaled PNG matched exactly. Text differed by at most one channel level. The curved edge had a mean absolute channel difference of 0.64, a 99th-percentile difference of 12 and a maximum of 32 on a 0–255 scale. Those subpixel antialiasing differences passed the existing visual tolerances. The fixture exercises a representative set of rendering operations at the tested display settings. [Checked-in pixel reference](webview2-1440p-rtx3080-reference.json) · [Quality comparisons](../../tools/profiling/backend-bench/QualityChecks.h)

## Reproduction

Use the same Windows display scale and GPU for both captures. The checked-in reference contains the actual original pixels and capability readings for the machine described above. On another graphics stack, capture its own reference with the original helper using `-QualityOnly -GraphicsQuality` and use the resulting `result.json`. With Starfield closed, grade the rebuilt helper in a fresh output directory. The budget checker returns a failure on any measured overrun. [Original reference](webview2-1440p-rtx3080-reference.json) · [Benchmark scripts and prerequisites](../../tools/profiling/backend-bench/README.md#matched-webview2-quality-at-150)

```powershell
xmake build osfui-webview2-host
$candidateHost = 'build/windows/x64/releasedbg/osfui_webview2_host.exe'
$reference = 'docs/benchmarks/webview2-1440p-rtx3080-reference.json'
pwsh tools/profiling/Compare-Backends.ps1 -WebView2Host $candidateHost -QualityReference $reference -GraphicsQuality -SampleTransitionMemory -Repetitions 3 -OutDir build/memory-verification
pwsh tools/profiling/Summarize-Backends.ps1 -RunDir build/memory-verification
python tools/profiling/check_budgets.py --desktop build/memory-verification/summary.json
```

The desktop budget suite (`Test-Performance.ps1 -Desktop`) requests a 50 ms sampling interval through view creation, mode changes, warmup and steady state. The observed median interval on this machine was 61.8 ms. Direct comparisons enable the same sampler with `-SampleTransitionMemory`. The helper's Windows job defines process membership, including nested Chromium sandbox jobs. A CPU-only fixture verifies that an unrelated process with a matching parent PID is excluded. Shorter-lived peaks between samples can still be missed. [Sampler regression test](../../tools/profiling/backend-bench/process_sampler_tests.cpp)
