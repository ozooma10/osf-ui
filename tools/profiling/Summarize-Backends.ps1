[CmdletBinding()]
param([Parameter(Mandatory)][string]$RunDir)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$RunDir = [IO.Path]::GetFullPath($RunDir)
$metadata = Get-Content -LiteralPath (Join-Path $RunDir 'metadata.json') -Raw | ConvertFrom-Json
$phaseNames = @('idle','canvas','dom','three_views','mixed10','mixed30')
if ($metadata.lifecycle -or $metadata.coldOpen) { throw 'Performance phases require a performance run.' }
$runs = @()
foreach ($directory in Get-ChildItem -LiteralPath $RunDir -Directory -Force) {
    if ($directory.Name -notmatch '^(cef|webview2)-(\d+)p-r(\d+)$') { continue }
    $backend = $Matches[1]
    $height = [int]$Matches[2]
    $repeat = [int]$Matches[3]
    if ($backend -notin $metadata.backends -or $height -notin $metadata.heights -or
        $repeat -lt 1 -or $repeat -gt $metadata.repetitions -or
        $directory.Name -cne "$backend-${height}p-r$repeat") { throw "Unexpected run: $($directory.Name)" }
    if (Test-Path -LiteralPath (Join-Path $directory.FullName 'contention.json')) { throw "Game contention invalidated $($directory.Name)." }
    $file = Join-Path $directory.FullName 'result.json'
    if (-not (Test-Path -LiteralPath $file)) { throw "Missing result: $file" }
    $data = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
    if ($data.status -ne 'passed' -or -not $data.shutdown_clean -or $data.exit_code -ne 0) { throw "Failed run: $file" }
    if ($data.height -ne $height -or $data.diagnostic_no_output -or
        @($data.phases).Count -ne $phaseNames.Count -or
        (Compare-Object $phaseNames @($data.phases.name)) -or
        @($data.phases | Where-Object { $_.bridge_replies -lt 1 }).Count) { throw "Incomplete performance evidence: $file" }
    if (@($data.phases | Where-Object { $_.invalid_markers -ne 0 }).Count) { throw "Invalid rendered frames: $file" }
    $accounting = @('bridge_sent','bridge_missing','bridge_replies_after_window')
    if (@($data.phases | Where-Object {
        $_.PSObject.Properties['bridge_sent'] -or $_.PSObject.Properties['bridge_missing'] -or
        $_.PSObject.Properties['bridge_replies_after_window']
    }).Count) {
        foreach ($phase in $data.phases) {
            foreach ($key in $accounting + 'bridge_replies') {
                $field = $phase.PSObject.Properties[$key]
                if (!$field -or ($field.Value -isnot [long] -and $field.Value -isnot [int]) -or $field.Value -lt 0) {
                    throw "Invalid bridge count $key for $($phase.name) in $file"
                }
            }
            if ($phase.bridge_missing -ne 0 -or $phase.bridge_sent -ne $phase.bridge_replies -or
                $phase.bridge_replies_after_window -gt $phase.bridge_replies) {
                throw "Incomplete bridge replies for $($phase.name) in $file"
            }
        }
    }
    $runs += [pscustomobject]@{ backend=$backend; name=$directory.Name; data=$data }
}
$expected = $metadata.repetitions * @($metadata.heights).Count * @($metadata.backends).Count
if ($runs.Count -ne $expected) { throw "Expected $expected runs; found $($runs.Count)." }
function Stats($Values) {
    $sorted = @($Values | Where-Object { $null -ne $_ } | Sort-Object)
    if (-not $sorted.Count) { return $null }
    $n = $sorted.Count
    $middle = [int][math]::Floor($n/2)
    $median = if ($n % 2) { $sorted[$middle] } else { ($sorted[$middle-1]+$sorted[$middle])/2 }
    [pscustomobject]@{ median=[double]$median; min=[double]$sorted[0]; max=[double]$sorted[-1]; n=$n }
}
$metrics = @('unique_fps','delivered_fps','cpu_core_percent','private_commit_mean_mib','private_commit_peak_mib','bridge_rtt_p50_ms','bridge_rtt_p95_ms','frame_interval_p95_ms','unique_interval_p95_ms','consumer_copy_p95_ms','gpu_engine_sum_mean_percent','processes')
$rows = @(); $startup = @()
foreach ($height in $metadata.heights) {
    foreach ($backend in $metadata.backends) {
        $selected = @($runs | Where-Object { $_.backend -eq $backend -and $_.data.height -eq $height })
        $startup += [pscustomobject]@{ height=$height; backend=$backend; runtime=$selected[0].data.runtime; first_content_ms=(Stats @($selected | ForEach-Object { $_.data.startup_ms.first_content })); shutdown_ms=(Stats @($selected | ForEach-Object { $_.data.shutdown_ms })) }
        foreach ($phase in $phaseNames) {
            $values = @($selected | ForEach-Object { $_.data.phases | Where-Object { $_.name -eq $phase } })
            $row = [ordered]@{ height=$height; backend=$backend; phase=$phase }
            foreach ($metric in $metrics) { $row[$metric] = Stats @($values | ForEach-Object { $_.$metric }) }
            $row.bridge_replies_total = [long]($values.bridge_replies | Measure-Object -Sum).Sum
            if (@($values | Where-Object { $_.PSObject.Properties['bridge_sent'] }).Count -eq $values.Count) {
                $row.bridge_sent_total = [long]($values.bridge_sent | Measure-Object -Sum).Sum
                $row.bridge_replies_after_window = [long]($values.bridge_replies_after_window | Measure-Object -Sum).Sum
            }
            if (@($values | Where-Object { $_.PSObject.Properties['bridge_rtt_p99_ms'] }).Count -eq $values.Count) {
                $row.bridge_rtt_p99_ms = Stats @($values.bridge_rtt_p99_ms)
                $row.bridge_rtt_max_ms = Stats @($values.bridge_rtt_max_ms)
                if (@($values | Where-Object { $_.PSObject.Properties['bridge_rtt_threshold_ms'] }).Count -eq $values.Count) {
                    $thresholds = @($values.bridge_rtt_threshold_ms | Sort-Object -Unique)
                    if ($thresholds.Count -ne 1) { throw "Inconsistent bridge RTT threshold: $backend/$phase" }
                    $row.bridge_rtt_threshold_ms = $thresholds[0]
                    $row.bridge_replies_over_threshold = [long]($values.bridge_replies_over_threshold | Measure-Object -Sum).Sum
                }
            }
            if ($metadata.PSObject.Properties['sampleTransitionMemory'] -and $metadata.sampleTransitionMemory) {
                $peaks = foreach ($value in $values) {
                    $trace = $value.transition_memory
                    if (!$trace.samples.Count -or !$trace.peaks.phase -or !$trace.peaks.steady -or
                        @($trace.samples | Where-Object { $_.processes -lt 1 -or $_.unreadable_processes -ne 0 }).Count) {
                        throw "Incomplete job memory samples: $backend/$phase"
                    }
                    $trace.peaks.phase.private_commit_mib
                }
                $row.phase_private_commit_peak_mib = Stats @($peaks)
            }
            if ($phase -in 'mixed10','mixed30') {
                if (@($values | Where-Object { $_.PSObject.Properties.Name -contains 'invalid_hud_pixels' -and $_.invalid_hud_pixels -ne 0 }).Count) { throw "Incorrect HUD erase pixels: $backend/$phase" }
                $row.layers = @(foreach ($layer in 'menu','hud','static_overlay') {
                    $measurements = @($values | ForEach-Object { $_.layers | Where-Object { $_.name -eq $layer } })
                    if ($measurements.Count -ne $selected.Count -or @($measurements | Where-Object { $_.invalid_markers -ne 0 }).Count) { throw "Missing/invalid mixed layer: $backend/$phase/$layer" }
                    [pscustomobject]@{ name=$layer; unique_fps=(Stats @($measurements.unique_fps)); gap_p95_ms=(Stats @($measurements.unique_interval_p95_ms)) }
                })
            }
            $rows += [pscustomobject]$row
        }
    }
}
$summary = [ordered]@{ metadata=$metadata; runs=$runs.Count; phases=$rows; startup=$startup }
$summary | ConvertTo-Json -Depth 15 | Set-Content -LiteralPath (Join-Path $RunDir 'summary.json') -Encoding utf8
function Encode([string]$Text) { [Net.WebUtility]::HtmlEncode($Text) }
function Number($Metric) { if ($null -eq $Metric) { return 'unavailable' }; '{0:N2}' -f $Metric.median }
function Cell($Metric) { if ($null -eq $Metric) { return '<td>unavailable</td>' }; '<td title="Range {0:N2}–{1:N2}; n={2}">{3}</td>' -f $Metric.min,$Metric.max,$Metric.n,(Number $Metric) }
$html = [Text.StringBuilder]::new()
$null = $html.Append(@'
<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>OSF UI backend performance comparison</title><style>
body{max-width:1350px;margin:40px auto;padding:0 24px;font:16px/1.55 system-ui,sans-serif;color:#172538;background:#f5f7fa}h1{font-size:32px;margin-bottom:4px}h2{margin-top:32px}table{border-collapse:collapse;width:100%;background:white;font-variant-numeric:tabular-nums}th,td{padding:10px 12px;text-align:right;border-bottom:1px solid #dbe1e8}th{background:#e7edf5}td:first-child,td:nth-child(2),th:first-child,th:nth-child(2){text-align:left}tr.cef{background:#edf7f5}.note{background:white;border-left:4px solid #52749b;padding:14px 20px;margin:20px 0}.small{font-size:14px;color:#46596f}.scroll{overflow:auto}code{font-size:13px;overflow-wrap:anywhere}a{color:#225b9b}li{margin:7px 0}
</style><h1>OSF UI: WebView2 and CEF</h1>
<p>Measured desktop helper performance. This is not a Starfield FPS benchmark.</p>
'@)
$null = $html.Append("<p><b>Machine:</b> $(Encode $metadata.cpu[0].Name) · $(Encode $runs[0].data.adapter) · $(Encode $metadata.os.Caption)</p>")
$null = $html.Append("<p class='small'>Started $(Encode $metadata.started). $($runs.Count) successful sessions; $($metadata.repetitions) repetitions per backend/resolution. Each workload: $($metadata.warmupSeconds)s warmup + $($metadata.measureSeconds)s measured. Tables show the median; hover a cell for the observed range.</p>")
$null = $html.Append(@'
<div class="note"><b>Read the units carefully.</b> CPU 100% means one fully occupied logical CPU, not the whole machine. Memory is summed process-private committed memory, not physical resident RAM or VRAM. New frames/s counts changes in a marker read from completed output textures; output/s includes repeated markers. The static page should produce no new frames. Bridge RTT is a native-to-JavaScript echo, not input-to-photon latency.</div>
'@)
foreach ($height in $metadata.heights) {
    $null=$html.Append("<h2>$([int]($height*16/9)) × $height</h2><div class='scroll'><table><thead><tr><th>Workload</th><th>Backend</th><th>New frames/s</th><th>Output/s</th><th>CPU (% of one core)</th><th>Private commit (MiB)</th><th>Bridge p95 (ms)</th><th>New-frame gap p95 (ms)</th><th>GPU engine sum (%)</th></tr></thead><tbody>")
    foreach ($phase in $phaseNames) {
        foreach ($backend in $metadata.backends) {
            $row=$rows | Where-Object { $_.height -eq $height -and $_.backend -eq $backend -and $_.phase -eq $phase }
            $label=@{idle='Static menu';canvas='Canvas animation';dom='Animated menu';three_views='Three canvas views';mixed10='Menu + 10 Hz HUD + static overlay';mixed30='Menu + 30 Hz HUD + static overlay'}[$phase]
            $null=$html.Append("<tr class='$backend'><td>$label</td><td>$backend</td>")
            foreach ($metric in 'unique_fps','delivered_fps','cpu_core_percent','private_commit_mean_mib','bridge_rtt_p95_ms','unique_interval_p95_ms','gpu_engine_sum_mean_percent') { $null=$html.Append((Cell $row.$metric)) }
            $null=$html.Append('</tr>')
        }
    }
    $null=$html.Append('</tbody></table></div>')
    $tailRows = @($rows | Where-Object { $_.height -eq $height -and
        ($_.PSObject.Properties['bridge_rtt_p99_ms'] -or $_.PSObject.Properties['bridge_replies_after_window']) })
    if ($tailRows.Count) {
        $null=$html.Append('<h3>Bridge latency across repetitions</h3><table><tr><th>Workload</th><th>Backend</th><th>Median p99 (ms)</th><th>Slowest reply (ms)</th><th>Replies over threshold</th><th>Replies after phase end</th></tr>')
        foreach ($row in $tailRows) {
            $slow = if ($row.PSObject.Properties['bridge_replies_over_threshold']) {
                "$($row.bridge_replies_over_threshold) / $($row.bridge_replies_total) over $($row.bridge_rtt_threshold_ms) ms"
            } else { 'unavailable' }
            $p99 = if ($row.PSObject.Properties['bridge_rtt_p99_ms']) { Cell $row.bridge_rtt_p99_ms } else { Cell $null }
            $maximum = if ($row.PSObject.Properties['bridge_rtt_max_ms']) { '{0:N2}' -f $row.bridge_rtt_max_ms.max } else { 'unavailable' }
            $late = if ($row.PSObject.Properties['bridge_replies_after_window']) { $row.bridge_replies_after_window } else { 'unavailable' }
            $null=$html.Append("<tr><td>$($row.phase)</td><td>$($row.backend)</td>$p99<td>$maximum</td><td>$slow</td><td>$late</td></tr>")
        }
        $null=$html.Append('</table>')
    }
    if ('mixed10' -in $phaseNames) {
        $null=$html.Append('<h3>Mixed-view freshness by layer</h3><table><tr><th>Workload / layer</th><th>Backend</th><th>New frames/s</th><th>Gap p95 (ms)</th></tr>')
        foreach ($row in @($rows | Where-Object { $_.height -eq $height -and $_.phase -in 'mixed10','mixed30' })) {
            foreach ($layer in $row.layers) { $null=$html.Append("<tr><td>$($row.phase) / $($layer.name)</td><td>$($row.backend)</td>$(Cell $layer.unique_fps)$(Cell $layer.gap_p95_ms)</tr>") }
        }
        $null=$html.Append('</table>')
    }
}
$variable = @($rows | Where-Object { $_.unique_fps.median -gt 0 -and $_.unique_fps.min -lt $_.unique_fps.median * 0.8 })
if ($variable.Count) {
    $null=$html.Append('<h2>Observed variation</h2><p>Some repetitions were substantially slower than their median. The measurements do not identify the cause; retain these ranges when judging consistency.</p><ul>')
    foreach ($row in $variable) { $null=$html.Append(('<li>{0} / {1}p / {2}: {3:N1}–{4:N1} new frames/s across repetitions.</li>' -f $row.backend,$row.height,$row.phase,$row.unique_fps.min,$row.unique_fps.max)) }
    $null=$html.Append('</ul>')
}
$null=$html.Append('<h2>Fresh-profile startup and shutdown</h2><table><thead><tr><th>Resolution</th><th>Backend/runtime</th><th>First content (ms)</th><th>Shutdown (ms)</th></tr></thead><tbody>')
foreach ($row in $startup) { $null=$html.Append("<tr class='$($row.backend)'><td>$($row.height)p</td><td>$(Encode $row.runtime)</td>$(Cell $row.first_content_ms)$(Cell $row.shutdown_ms)</tr>") }
$null=$html.Append(@'
</tbody></table><h2>Method and limits</h2><ul>
<li>Each session uses the same local pages and viewport with a fresh profile. Backend order alternates by repetition. The startup table records the actual browser runtime versions. OS disk caches are warm.</li>
<li>Canvas: 700 moving translucent circles at a target 60 updates/s. Animated menu: 160 DOM cards with transforms and bar-width changes. Three-view case renders three full-size overlapping canvas documents; visible frame counts describe the topmost output.</li>
<li>Mixed cases: animated menu at 60 Hz, small transparent HUD at 10 or 30 Hz, and a static translucent overlay. Each layer has a separate visible marker. The main table reports menu freshness; the layer table reports all three. Static-overlay changes must remain zero. This is a synthetic workload, not a measured content mod.</li>
<li>All phases include a 10 Hz bridge echo and a 1 Hz page statistics message. Static mode has no pixel changes but retains a lightweight requestAnimationFrame callback. Developer mode is off.</li>
<li>The consumer opens the real shared textures/fence, performs a GPU copy, and reads a 32×32 binary marker in one completed readback before acknowledging the slot. Mixed cases read three markers and same-frame HUD erase/bar/background references. That common consumer overhead is outside reported browser CPU. There is no Starfield scene, D3D12 blend, game contention, frame generation, or MO2 cache preparation in these numbers.</li>
<li>CPU and memory cover the helper and its discovered descendants. Shared DWM/system services are excluded. The GPU column sums per-process engine counters; it can exceed 100% and is not total GPU utilization. It does not capture all Windows composition work, so do not use it alone to rank total GPU cost.</li>
<li>Completed texture markers were valid and both helpers exited normally in every included run. These short synthetic runs do not establish long-session stability, real-mod performance, controller behavior, or multi-GPU compatibility.</li>
</ul><h2>Reproducibility</h2><p>Full samples, frame timing statistics, process counts, screenshots, and event logs are retained beside this report. <a href="summary.json">Aggregated data</a> · <a href="metadata.json">Machine and binary hashes</a></p><table><thead><tr><th>File</th><th>SHA-256</th></tr></thead><tbody>
'@)
foreach ($hash in $metadata.hashes) { $null=$html.Append("<tr><td>$(Encode $hash.Path)</td><td><code>$(Encode $hash.Hash)</code></td></tr>") }
$null=$html.Append('</tbody></table></html>')
$html.ToString() | Set-Content -LiteralPath (Join-Path $RunDir 'comparison.html') -Encoding utf8
$rows | Select-Object height,backend,phase,@{n='fps';e={$_.unique_fps.median}},@{n='cpu';e={$_.cpu_core_percent.median}},@{n='MiB';e={$_.private_commit_mean_mib.median}},@{n='bridgeP95';e={$_.bridge_rtt_p95_ms.median}} | Format-Table
Write-Host "Report: $(Join-Path $RunDir 'comparison.html')"
