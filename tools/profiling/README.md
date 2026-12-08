# Profiling

## Check a change against the budgets

From the repository root, with Starfield closed, run the first command for a routine change. Run the second on a quiet Windows desktop for rendering, input or transport changes. It builds both browser helpers from the checkout before measuring them.

```powershell
pwsh tools/profiling/Test-Performance.ps1
pwsh tools/profiling/Test-Performance.ps1 -Desktop -EveryRun -Web
```

`-Desktop` checks the process-private commit ceiling across each entire phase, including view creation, mode changes, warmup and steady rendering. A dedicated worker reads the memory counters for the benchmark job about 20 times a second, adding a small sampling cost outside the frame loop. The earlier `-SampleTransitionMemory` argument remains accepted. For output comparisons, use the [matched 1440p pixel and graphics checks](backend-bench/README.md#matched-webview2-quality-at-150).

For a timing soak, use at least `-Seconds 30 -Warmup 3 -Repetitions 3`. With `-EveryRun`, a single repetition over a desktop limit fails the check. Phase results also record the bridge maximum, p99, late replies and the number above the configured p95 limit. See the [1440p timing investigation](../../docs/benchmarks/webview2-timing-1440p.md) and the [1440p memory comparison](../../docs/benchmarks/webview2-memory-1440p.md).

The runner builds optimized fixtures with CMake and Visual Studio 2026 x64, runs the profiler tests, and retains raw samples, executable hashes, revision, machine and budget results under `build/performance/`. It needs PowerShell 7, Python 3 and the repository's nlohmann_json headers. Use `-JsonInclude` for an alternate include directory. The desktop build uses xmake and the project's browser SDKs. To measure an existing package, pass `-WebView2Host` and `-CefHost` with the exact executables.

| Measurement | Workload | Budget statistic |
| --- | --- | --- |
| Native bridge | Two pumps with 256 parked events and 128 registered views. Replace a 512-item retained inventory and publish it to eight pages before and after hello | Median of 21 warmed batch means, µs per operation |
| Input and frame transport | Encode mouse IPC, drain eight relative-pointer packets, publish/record/submit/retire a shared frame | Same batch statistic, CPU only |
| World Screens | Read unchanged demand and rebind at 4,096 bindings across 64 views | Same batch statistic with engine doubles |
| Page SDK and navigation (`-Web`) | Dispatch a 512-item state envelope through the shipped bridge and navigate a 512-button grid using the shipped gamepad helper | Median µs per update or focus move in headless Edge with DOM layout. Requires Node and Edge, optionally `OSFUI_EDGE_EXE` |
| View cache | Prepare 1, 8, 32 and 128 providers on disk, change one provider, remove a stale entry | Elapsed ms for cold, changed and cleanup operations, and the median of seven warm preparations. CSV includes I/O counters |
| Both desktop hosts | Startup, static menu, canvas, animated DOM, overlapping views, and menus with 10/30 Hz HUDs | Highest observed process-tree private commit and static-layer change rate. Median across repetitions for startup, shutdown, CPU, bridge p95, copy/wait p95, new frames/s, p95 gap between changes and HUD freshness |
| In-game | Whole-game frame intervals for a matched save, camera, frame cap and UI state | PresentMon p95 and p99 in ms for each supplied capture |

[budgets.json](budgets.json) contains editable starting limits. The desktop floor of 30 distinct animated frames/s, 8 ms bridge p95 and 16.67 ms consumer copy/wait p95 apply to each active scenario where measured. The game limits of 20 ms p95 and 25 ms p99 assume a 60 Hz target. Select a separate budget file with `-Budgets` for a different target. Keep limits fixed across a comparison and retain the raw samples to detect smaller regressions inside the ceilings.

The checker exits **0** when the requested evidence passes, **1** on a budget miss, and **2** for invalid or missing measurements. Cache retries invalidate a timed run. A measurement or build failure also stops the runner. To check an existing desktop summary or an in-game capture:

```powershell
python tools/profiling/check_budgets.py --desktop build/backend-comparison/<run>/summary.json --every-run
python tools/profiling/check_budgets.py --game build/profiles/osfui/<capture>/summary.json --report build/game-budget.json
```

For game-specific costs, record the closed UI, focused menu, animated HUD and (when enabled) a bound World Screen. Use WPR stacks for OSFUI.dll and the World Screens DLL, PresentMon for frame pacing and the lifecycle soak below for resource drift. The desktop fixtures measure isolated costs. Live engine hooks, D3D12 blending in Starfield, actual controller latency and long-session resource growth require a game capture.

## Desktop backend comparison

For provider-density startup preparation, use the isolated
[view-cache benchmark](view-cache/README.md). It measures the production cache
implementation separately from browser rendering and the game thread.

`Compare-Backends.ps1` runs both built browser helpers with isolated profiles, identical local workloads, and a real shared-texture consumer. It does not launch Starfield or change player settings. See [the benchmark method](backend-bench/README.md) for what these measurements establish.

```powershell
pwsh tools/profiling/Compare-Backends.ps1
pwsh tools/profiling/Summarize-Backends.ps1 -RunDir build/backend-comparison/<timestamp>
```

## In-game capture

Measure OSF UI from outside the shipping DLL. `Capture-OSFUI.ps1` samples the following roles and writes `summary.md` and `summary.json` to `build/profiles/osfui/<timestamp>-<label>/`.

| Role | Processes |
| --- | --- |
| `Game` | Starfield with the in-process `OSFUI.dll` compositor and runtime |
| `OSFUIHost` | Native WebView2 or CEF host for the selected game PID, including surface hosts |
| `WebView2` | `msedgewebview2.exe` descendants of that host |
| `CEF` | CEF subprocesses descending from the game’s CEF hosts |

Sampled: CPU, working set, private bytes, handles, threads, I/O, per-process GPU engine occupancy, GPU memory, and NVIDIA power/clock/temperature when `nvidia-smi` exists. WPR adds CPU stacks and GPU queue activity. PresentMon (optional) adds frame-time, GPU-time, and latency percentiles.

## Capture

Run from an elevated PowerShell 7. Fix the save, camera, resolution, render scale, frame cap, and Frame Generation before comparing runs. A five-second countdown lets you refocus Starfield.

```powershell
# Steady state or hitch, CPU+GPU stacks
.\tools\profiling\Capture-OSFUI.ps1 -Label webview-visible-1440p -DurationSeconds 60 -WprProfile CpuGpu

# Lifecycle / memory soak, low overhead
.\tools\profiling\Capture-OSFUI.ps1 -Label open-close-soak -DurationSeconds 1800 -IntervalSeconds 5 -WprProfile None

# First-level triage: file I/O, hard faults, waits
.\tools\profiling\Capture-OSFUI.ps1 -Label first-open-hitch -DurationSeconds 30 -WprProfile General -OpenWpa
```

PresentMon: put an official console binary on `PATH`, under `external/presentmon`, or pass `-PresentMonPath`. It captures only the Starfield PID alongside WPR. The FrameView SDK copy is not auto-selected; it fails these arguments. Without PresentMon, read present scheduling from the WPR ETL.

## Scenarios

Capture each for 60 seconds, three times, and use the median. Warm the save and page once unless first-open is the subject.

| ID | State | Isolates |
| --- | --- | --- |
| A0 | OSF UI disabled, matched launch | Game-only baseline |
| A1 | Loaded, no view opened | Resident hidden cost |
| A2 | Opened once, then closed | Post-warm hidden and cache cost |
| A3 | Static focused menu | WebView2 composition, WGC copy, D3D12 blend |
| A4 | Animated/interactive page | JS/layout/paint and capture cadence |
| A5 | Passive HUD during gameplay | Non-capturing presentation cost |

Repeat A1-A5 at 1080p, 1440p, and 4K, and the key pair with Frame Generation off and on. Change one variable at a time. For lifecycle, run 100 open/close cycles or 30 minutes and judge private bytes, dedicated GPU memory, handles, and threads back in the same hidden state; a leak stays monotonic and never plateaus.

## Read the results

The summary reports CPU (mean/p95/peak by role), RAM and VRAM maxima and drift, GPU engine occupancy, handle/thread drift, and PresentMon frame pacing (p50/p95/p99, 1% low, CPU/GPU busy, latency).

In WPA with `trace.etl`:

1. **CPU Usage (Sampled)**: group by Process > Module > Stack; filter Starfield to `OSFUI.dll`. Load PDBs from the symbol path printed after capture.
2. **GPU Usage**: `OSFUIHost` Copy-engine work is the WGC/D3D11 transport. The D3D12 blend runs inside Starfield, so use the A0/A1/A2 delta.
3. `General` captures: rule out disk I/O, hard faults, context switches, and waits before blaming OSF UI.
4. Check p95/p99 in the PresentMon summary even when average FPS is flat.

Act only on a hotspot or slope that repeats across runs and regresses against its matched baseline. If external traces cannot separate it, add narrow opt-in instrumentation: D3D11/D3D12 timestamp queries around copy and blend, plus QPC spans for renderer update, bridge pumping, frame publish/consume, and dropped waits.
