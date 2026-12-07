# Starfield in-game frame-time comparison

WebView2 on dev. The baseline was d876e932 and the candidate was a1ea8bf6. Lower frame intervals are better.

| State | Mean before / after, ms | p50 before / after, ms | p95 before / after, ms | p99 before / after, ms |
|---|---:|---:|---:|---:|
| closed | 16.666 / 16.666 | 16.655 / 16.656 | 17.255 / 17.318 | 17.698 / 18.005 |
| menu | 16.666 / 16.666 | 16.656 / 16.657 | 17.142 / 17.207 | 17.913 / 18.032 |
| hud | 16.666 / 16.666 | 16.660 / 16.658 | 17.244 / 17.297 | 18.159 / 18.229 |

The mean was 16.67 ms in all six build/state combinations. Closed-UI p99 was 0.31 ms higher on the optimized build. All three closed-UI repetitions had higher p99 than all three baseline repetitions. The menu and HUD p99 ranges overlapped. Each build had one launch, with the baseline first, which limits attribution of the closed-UI difference.

[Comparison chart](frame-times.png)

## Method

Three 60-second windows per state and build. Each table cell is the median of the three per-window statistics. Each build ran in its own fresh Starfield process. Both used the same disposable save and co-save, stock graphics, stationary player, private MO2 profile and production OSF Settings package. The HUD and non-pausing menu used the same animated browser fixture. Both pages were warmed before the closed measurement. The harness checked visible markers, page readiness, menu focus, and HUD animation. Host visibility logs confirmed the expected two-page state throughout every window. Both sessions closed cleanly and restored the original browser storage.

The captured game client was 2560 × 1440 on an RTX 3080 with a 60 Hz display. Frame generation was off. Save SHA-256 D715230C33DCAC3100ED70156F143DAA92D0F0B692E481435559C1F999FECC68.

The same scratch-only QPC probe recorded the interval between consecutive ScaleformEnd render passes in both builds. Samples exclude state transitions. Windows denied PresentMon access, so panel scan-out, present drops and GPU execution time are unavailable. Results describe this save and machine. Baseline ran first, so run order and background activity can affect small differences.

[Per-window measurements](runs.csv) · [Environment and raw summary](summary.json)

## Repeatability

Each range spans the three 60-second measurements for that state and build.

| State | Before p95 range, ms | After p95 range, ms | Before p99 range, ms | After p99 range, ms |
|---|---:|---:|---:|---:|
| closed | 17.225–17.257 | 17.300–17.367 | 17.685–17.845 | 17.912–18.102 |
| menu | 17.128–17.263 | 17.128–17.234 | 17.866–18.037 | 17.967–18.122 |
| hud | 17.205–17.393 | 17.255–17.354 | 17.754–18.173 | 18.120–18.251 |

## Supporting evidence

The 18 frame-interval CSVs in this directory contain 64,795 intervals. The timing windows include the observed cell, position, foreground state and open menus. The captured views are available for the [baseline menu](before-menu.png), [baseline HUD](before-hud.png), [optimized menu](after-menu.png) and [optimized HUD](after-hud.png).

The separate desktop run exercised both browser hosts. [Desktop comparison](desktop/comparison.html) · [WebView2 lifecycle checks](desktop/webview2-lifecycle.json) · [CEF lifecycle checks](desktop/cef-lifecycle.json)
