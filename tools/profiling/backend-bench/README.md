# Browser helper benchmark

This runs the built WebView2 and CEF helpers against the same desktop consumer of the current host protocol. It is independent of Starfield, SFSE, MO2, player settings, and installed browser profiles. It starts real Chromium processes and GPU work; run it deliberately on an otherwise quiet desktop.

Build both helpers first (`xmake build 'OSF UI'` with the WebView2 edition selected, then `xmake build osfui-cef-host`). `-WebView2Host` and `-CefHost` point at helpers built elsewhere, such as the package build folders. Then run `pwsh tools/profiling/Compare-Backends.ps1` from the repository root. Defaults: three repetitions, 1920×1080 and 2560×1440, six workloads per session, three seconds warmup and ten seconds measured per workload. Each session receives a new profile. Backend order reverses every other repetition. Output goes to a new `build/backend-comparison/<timestamp>` directory; existing output directories are refused.

Close Starfield normally first. The runner checks before starting and once per second during each session. If the game starts, the current session finishes and is marked with `contention.json`; the comparison stops and the summarizer rejects it. The runner never closes the game. Other background GPU work can also distort results and should be avoided.

The consumer selects the high-performance DXGI adapter and passes its LUID to both helpers. Each completed frame is copied on the GPU into an owned texture. A 32x32 marker is read after a completion fence, before acknowledging the ring slot. Eight RGB blocks encode the full 24-bit serial with binary channels; the decoder rejects the middle third of each channel's range and nonopaque samples. This tolerates both quantization and cross-channel color conversion in WGC without losing serial bits. It verifies nonblank content and counts changed frames rather than duplicated captures. Screenshots are read outside measurement windows. The benchmark's own process and copy cost are excluded from reported browser CPU, but the extra GPU work remains part of this environment. Run the marker and HUD probe checks with `ctest --test-dir build/backend-bench -C Release --output-on-failure`.

Measurements:

- Fresh-process/fresh-profile time to hello, document load, first frame, and first validated content. OS caches are not cleared, so these are not cold-boot startup numbers.
- New output frames per second, delivered messages, frame-gap percentiles, and consumer copy/wait timing. A static page producing zero new frames is expected.
- Native-to-JavaScript echo round-trip latency at 10 Hz. Each phase records p50, p95, p99, its slowest reply and the count above the configured p95 limit. The summary shows the slowest individual reply across repetitions and the total exceeding the limit. `Compare-Backends.ps1 -Budgets <path>` selects the threshold from `desktop.bridge_rtt_p95_ms`. The qualification gate still uses p95. The echo measures page messaging independently of mouse/controller input-to-photon latency.
- CPU time summed across processes in the benchmark's Windows job, including nested Chromium sandbox jobs. 100% means one logical CPU. Exited processes discovered during earlier samples remain in the CPU accounting.
- Summed process-private committed memory, working set, and process counts, with per-process memory snapshots for attribution. Private commit is not resident RAM or VRAM. Summed working set may count shared pages multiple times.
- Optional Windows GPU Engine counters, summed across descendant processes/engines. This is not a whole-GPU utilization percentage, and excludes DWM and other shared services.

`Test-Performance.ps1 -Desktop` measures peak private commit across view creation, mode changes, warmup and steady rendering. For direct historical comparisons, `Compare-Backends.ps1` enables this additional series with `-SampleTransitionMemory`. A dedicated worker queries process memory approximately every 50 ms and checks the benchmark job for new processes every 250 ms. These counter reads add a small sampling cost outside the frame loop. Each raw phase includes `transition_memory.samples` and the highest observed total for the transition, warmup, steady interval and entire phase. The peak records include each process ID, its role when known and its contribution at that instant. Spikes between samples or in processes that exit before discovery can be missed. The one-second steady-state series remains available for comparison. Desktop qualification checks the full-phase peak and rejects incomplete evidence. See [the current budgets](../budgets.json).

Workloads in `view.html`: static 160-card menu; 700-circle canvas animation targeting 60 updates/s; animated DOM transforms and width changes; three overlapping full-size canvas views. The static page retains a lightweight requestAnimationFrame callback, one stats message per second, and the 10 Hz echo. Browser animation timers and OS composition cadence can limit output below the page's target update rate.

Two mixed cases combine a 60 Hz animated DOM menu, a small transparent HUD at
10 or 30 Hz, and a static translucent overlay. Separate markers expose each
layer through the others. Three binary markers and three HUD probe pixels are read in one GPU completion/map,
with independent freshness and gap statistics in `layers`; the main FPS column
describes the menu. Both animated layers must advance, every marker must remain
valid, and the static marker must remain unchanged. The HUD alternates widths;
its marker determines whether the probe must match an always-filled bar pixel or
an exposed background pixel from the same completed frame. The references must
remain distinct. This detects missing bars and trails from incomplete damage
copies without depending on pre-conversion RGB values. These synthetic cases exercise
sparse painting and mixed cadences; they do not represent a specific content mod.

The runner records binary, fixture and CEF scheduling source hashes, OS/CPU/GPU details, and actual runtime versions. The bundled CEF runtime and installed Evergreen may use different Chromium versions: results compare these shipped implementations, not CEF and WebView2 in the abstract. Developer mode stays off. Each helper and its children belong to a benchmark-owned kill-on-close job; normal pipe shutdown is attempted first and reported. A failed workload stops the run and preserves evidence.

`Summarize-Backends.ps1 -RunDir <path>` requires all expected runs to pass with valid markers and clean exit. It writes `summary.json` and a readable `comparison.html`, showing medians and observed ranges. The output/s column includes repeated top-view markers, while new frames/s counts changes; their difference helps expose redundant composites. A lower layer may legitimately change while the top-view marker stays unchanged. Raw JSON, logs, and PNGs remain available for inspection. Detailed bridge and capture timing are opt-in.

### Diagnosing timing outliers

The consumer collects process, CPU, private memory and PDH GPU counters on a worker so a slow 1 Hz sample leaves the main thread available to acknowledge shared frames. Frame rates and intervals use reader receipt times within the measured window. CPU percentages use the interval between process counter readings. Use `-SynchronousProcessSamples` to repeat the run with inline sampling and quantify its effect. `-BenchExecutable` selects a separately built consumer and skips the default build.

Add `-TraceTiming` to record `timing-<phase>.json` beside each result. Frame rows contain the slot, serial, marker and times for pipe receipt, main-thread dispatch, completed GPU readback and acknowledgement. Sample rows distinguish process discovery (including WMI for new processes), process counters and PDH collection. Native timestamps are microseconds relative to the steady measurement start and include the baseline and final samples. Page stats include rAF timestamps and drawn marker serials in each document’s performance clock. Each draw row contains the marker serial, rAF timestamp and time after drawing, in microseconds since the document’s time origin. WebView2 helpers with capture tracing also record their WGC stages. Use `-TraceBridge` with a trace-capable host for individual ping stages.

`Compare-Backends.ps1 -TraceBridge` traces each measured WebView2 ping through the existing page-message API. Use a matching rebuilt WebView2 host, consumer and fixture. Both native processes use Windows QPC. `bridge-client.csv` records the send, pipe-write completion, pipe-reader receipt and consumer dispatch. `bridge-host.csv` records pipe read, host UI-thread dispatch, entry and return of `PostWebMessageAsString`, the WebView message callback, outbound enqueue and the writer thread. Each marked echo includes the page listener’s entry and reply times. The regular workload sends the original payload and collects its usual RTT sample.

The runner writes per-phase distributions to `bridge-summary.json` and individual timings to `bridge-probes.jsonl`. Regenerate either file with `python tools/profiling/summarize_bridge.py <session-directory>`. The report retains every measured send and counts late and missing replies. Page timestamps use a separate document clock. The analyzer estimates its offset from the tightest host-call/callback bracket for that document. The two estimated one-way times carry the reported half-interval uncertainty, plus browser timer precision and any clock drift. The full post-to-callback time and native queue intervals use QPC directly. Correlate traces using the probe's `send_qpc` and `qpc_hz`.

The existing once-per-second page statistics also carry the time each page-side `postMessage` call returned. `js_send_to_post_returned` includes echo serialization and that call. `page_post_returned_to_callback_estimate` covers subsequent asynchronous delivery to the host. On browsers that expose the Long Tasks API, the page also reports tasks of at least 50 ms. The analyzer checks which tasks overlap the estimated interval from host post to page listener and reports coverage gaps. A match identifies an occupied page event loop during delivery. Task entries carry browsing-context attribution and millisecond duration precision. [W3C Long Tasks API](https://w3c.github.io/longtasks/)

For WebView2, run `python tools/profiling/summarize_capture.py <session-directory>` to correlate Windows capture timestamps with each publication and pipe receipt. The host holds up to 32,768 trace records per diagnostic session. The analyzer rejects a truncated trace. Leave per-frame tracing off for long budget soaks.

Use `Compare-Backends.ps1 -BridgeIdleOnly -Heights 1440 -Seconds 90 -Repetitions 1` for an isolated idle bridge trace. It records the native UI thread’s time in its message wait. For a Windows Chromium JSON trace with `blink.user_timing` and `toplevel.flow`, pass `--chromium-trace <file>` to `summarize_bridge.py` to match renderer sends by probe ID. Ordinary workload results also retain slow reply IDs and send/receipt times, plus gaps of at least two probe intervals between sends.

After summarizing a soak, grade each repetition with the worst observed value for each metric. This uses the existing thresholds and exposes a slow repetition even when the median passes.

```powershell
python tools/profiling/check_budgets.py --desktop build/soak/summary.json --every-run --report build/soak/budgets.json
```

### Matched WebView2 quality at 150%

The historical 1440p WebView2 workload used a 2560×1440 shared texture, a 2560×1440 CSS viewport and a page-reported device pixel ratio of 1.5. Each full-size scene canvas therefore allocated 3840×2160 backing pixels. Use the same Windows display scaling, adapter and WebView2 runtime for both captures. The check observes the reported scale and never forces it in the fixture.

```powershell
& tools/profiling/Compare-Backends.ps1 -QualityOnly -Repetitions 1 -WebView2Host $oldHost -OutDir build/quality-before
& tools/profiling/Compare-Backends.ps1 -Quality150 -Repetitions 1 -WebView2Host $newHost -OutDir build/quality-after -QualityReference build/quality-before/webview2-1440p-r1/result.json
```

`-QualityOnly` captures a static three-view reference. `-Quality150` also runs the six standard workloads and checks the scene canvas, CSS bounds, drawing transform, marker dimensions and DPR on every mode acknowledgement and measured page report. The consumer checks the real D3D11 slot descriptors, three independent markers, overlapping translucent layers, premultiplied half-alpha white and a transparent area. Horizontal stripes, vertical stripes and checkerboards alternate at the final texture's one-pixel pitch. Each pattern must retain at least 24 grayscale levels of mean contrast. When a reference is supplied, all 64 sampled detail values on each view must match within eight levels. The static readbacks run after the timed phases and save `quality.png` and measurements under `quality` in `result.json`.

### Rendered text, images and GPU APIs

For a Skia or GPU-backend change, add `-GraphicsQuality` to **both** reference and candidate commands above. This loads a separate local document after the timed phases and the 150% check. It captures a curved canvas path, small DOM text and an 8×8 PNG scaled to 32×32 pixels into `graphics.png`. It retains all RGB values for the three 32×32 regions in the result JSON. Each region must show contrast and intermediate colors. Reference comparison allows a mean absolute channel difference of 2 and a 99th-percentile difference of 20 on the 0–255 scale.

The graphics document draws a shader-colored triangle and reads the actual RGBA pixel in WebGL and WebGL2 when available. It requests a WebGPU adapter and device, runs a four-element compute shader, copies the output to a map-readable buffer and checks all four integers. The result records whether the secure origin exposes WebGPU and whether an adapter is available. Comparing a candidate checks the same capability values, extension and feature sets, adapter details and computed outputs as the reference. These capability probes run outside the standard performance workload.

The visible WebGL canvas preserves its drawing buffer after one shader draw. Alongside it, a muted inline video loops an embedded 640×360 H.264 clip. The generated clip has eight frames at 4 fps and reverses the two gray halves after one second. The document verifies that decoded frames advance. The native consumer checks both WebGL bands and both video bands in the same shared texture, then observes the reversed video bands with WebGL still present. Both playback phases and their RGBA values are recorded in `quality.graphics.captured_surfaces`. The reference comparison allows four levels per channel. Capture a fresh reference with the same graphics fixture when testing delegated composition.

The checked-in 1440p reference contains the measured pixels and GPU capabilities of the original WebView2 158.0.4370.61 helper on an RTX 3080 with Windows driver 32.0.16.2147 at 150% display scale. Its provenance includes SHA-256 hashes for the full result, capture metadata, both executables and both HTML fixtures. Use it directly on a matching system. For a different graphics stack or fixture, capture a reference with the original helper on that system. [1440p RTX 3080 reference](../../../docs/benchmarks/webview2-1440p-rtx3080-reference.json)

```powershell
& tools/profiling/Compare-Backends.ps1 -QualityOnly -GraphicsQuality -Repetitions 1 -WebView2Host $newHost -QualityReference docs/benchmarks/webview2-1440p-rtx3080-reference.json -OutDir build/graphics-reference-check
```

### Scheduler and lifecycle checks

Run these separately from the performance measurements:

```powershell
& tools/profiling/Compare-Backends.ps1 -SkipBuild -Lifecycle -Backends cef -Repetitions 1 -Heights 1080 -OutDir build/cef-scheduling/lifecycle-check
```

This fills the actual output ring, checks that bridge traffic stays responsive, switches to static content while blocked, and verifies that releasing acknowledgments publishes the pending pixels without a continuing paint stream. It then exercises hide/show, a 300-message burst, resize while blocked, destroy/reopen, and normal shutdown. Three additional static views use black, half-transparent white and half-transparent gray areas. Neutral colors keep the exact alpha-composition checks independent of display gamut conversion; reversing layer order still produces different expected pixels. Pixel reads verify all layers and their overlap, z-order changes, hide/reshow, and destroying the top layer. Screenshots retain the layer test output. Lifecycle results have no performance phases and should not be passed to the performance summarizer.

The results do not establish Starfield FPS, D3D12 compositing cost, MO2 materialization time, disk footprint, long-session stability, or performance of a particular mod's UI. Use the existing in-game capture workflow for those questions.

`-ColdOpen` is a separate first-frame diagnostic: it checks initial startup,
hides the first menu, then creates, reveals and destroys a second menu three
times. It retains the first frame of each presentation epoch and requires that
very first helper frame to be complete and contain the expected pixels. Results
include each first frame's serial, completion flag, marker and center pixel.
The native `--cold-legacy true` option supports a
locally copied legacy fixture under `bench/second` and checks center opacity.
Blank first frames remain failures of this strict probe even if a later frame
contains the page. This desktop consumer does not execute the game's Settings
preparation handshake or `SharedFrameState` queue. Consequently it cannot prove
or disprove the game-side fix that retains the latest frame arriving during that
handshake; use the native queue tests and the packaged cold launcher game check.

`-CefHost <exe>` selects an extracted historical package or diagnostic helper for
controlled comparisons. Metadata identifies that override and hashes the actual
host DLL/runtime beside the executable; source hashes describe the current
checkout, which may differ from an overridden binary. Failed runs retain the last
epoch, sampled layer pixels and a screenshot when the GPU remains available.

## Mouse side buttons

Run the consumer with `--runtime-check side-buttons` for each backend, using its
matching `--host` and a private `--profile`. Copy `runtime.html` to
`bench/main/index.html` under the `--views` directory and use `--width 1280
--height 720`. The page checks both button IDs, chorded presses, held-button
motion, release on focus loss, and browser history.

## CEF runtime acceptance

After building the CEF helper and this consumer, explicitly run the focused checks
with Node 24 and PowerShell 7 on an otherwise quiet Windows desktop:

```powershell
pwsh tools/build-cef-host.ps1
cmake --build build/backend-bench --config Release --parallel 4
node tools/profiling/Run-CefRuntimeChecks.mjs --out build/cef-runtime/my-run --adapter-indices 0,1
```

Adapter indices use DXGI high-performance ordering. Use `0` on a one-adapter PC;
the runner defaults to `0` and fails if a requested adapter is unavailable. These
checks use the production helper, private profiles, real Chromium processes and
completed GPU texture reads. They do not use the game or installed profiles.

- GPU selection requires ANGLE's reported renderer to match the requested DXGI
  adapter and validates pixels copied from the accelerated CEF texture.
- Storage writes localStorage, IndexedDB and a persistent cookie, immediately
  closes the pipe, and reads them back in a fresh helper process using that profile.
- Media checks HEAD, bounded/open/suffix/clipped ranges, 416, unmatched If-Range,
  and data/blob fetches. A generated 20-second PCM WAV must decode after forward,
  backward and near-end seeks. This does not qualify every video codec.
- View isolation checks fresh healthy-view pixels while a sibling closes its own
  browser, stalls during parsing, overflows its pending-message queue, fails to
  navigate, misses a reveal or loses its renderer. It checks that a game-requested
  navigation restores the sibling's presentation. Partial frames must retain
  the healthy pixels and complete frames must resume when the sibling is ready.

Only the crash check enables a temporary loopback debugging port. The runner
targets the private helper's `bench/second` page with `Page.crash`; the consumer
must receive its renderer-termination event and continue receiving main-view
frames. Each consumer owns a kill-on-close job for fallback cleanup, and passing
requires normal helper exit within the production client's six-second deadline.
The runner refuses an existing output directory, stops its own consumer if
Starfield starts, and records source/binary hashes, JSON results, logs and PNGs.
Use `--checks media` (or a comma-separated subset of `gpu,storage,media,isolation`)
for diagnosis, then use a fresh full run to qualify a final helper.
