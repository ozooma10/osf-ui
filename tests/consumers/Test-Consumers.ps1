<#
.SYNOPSIS
Checks that mods depending on OSF UI still work with a candidate OSF UI build.

.DESCRIPTION
Give it a folder of the dependent mods: Nexus archives (.zip/.7z/.rar, MO2 .meta sidecars
welcome) and/or already-extracted mod folders such as MO2\mods\<name>. See consumers.json for
the inventory and README.md for what each layer proves. Nothing here starts Starfield.

1. Static (check_consumers.py): Papyrus calls and callbacks against OSFUI.psc, page API members
   against the injected bridge and shared helpers, plugin ABI entry points/versions against the
   candidate OSFUI.dll, and files that would overwrite OSF UI's own. Compared with -BaselineRef.
2. Discovery (osfui-consumer-mods-tests): every manifest and 1.x settings schema goes through
   the plugin's real parsers, in a merged Data folder staged MO2-style.
3. Runtime: every discovered view opens in the candidate's real browser host (devMode console
   capture, networking denied, ready handshake answered). With -BaselinePackage the same views
   also run in the previous release's host and only new failures count as regressions.

Consumer SFSE plugins and Papyrus never run; their native and script behavior still needs an
in-game pass. Output goes to a new build\consumers\run-<time> folder; summary.md is the verdict.

.EXAMPLE
pwsh tests/consumers/Test-Consumers.ps1 -Mods C:\Downloads\osfui-consumers -BaselinePackage dist/OSF-UI-v2.0.0.zip

.EXAMPLE
pwsh tests/consumers/Test-Consumers.ps1 -SelfTest
#>
[CmdletBinding()]
param(
    [string]$Mods,
    [string]$Candidate = 'build/package/staging/webview2/Data',
    [string]$BaselineRef = 'v2.0.0',
    [string]$BaselinePackage,
    [string]$HostExe,
    [double]$Seconds = 5,
    [string]$Out,
    [switch]$SkipRuntime,
    [switch]$SelfTest
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
Set-Location $repo
if ($SelfTest) { $Mods = "$PSScriptRoot/fixtures/selftest"; $BaselinePackage = $null }
if (-not $Mods) { throw 'Pass -Mods <folder of dependent mod archives or extracted folders>, or -SelfTest.' }
$Mods = (Resolve-Path $Mods).Path
if (-not $Out) { $Out = Join-Path $repo ("build/consumers/run-" + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
if (Test-Path $Out) { throw "$Out exists; use a new folder." }
New-Item -ItemType Directory $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$python = (Get-Command python).Source
$sevenZip = @((Get-Command 7z -ErrorAction SilentlyContinue).Source, "$env:ProgramFiles\7-Zip\7z.exe") | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1

function Expand-Package([string]$Path, [string]$Destination) {
    # Each archive gets its own new, empty folder; nothing inside it is run.
    New-Item -ItemType Directory $Destination | Out-Null
    if ($Path -match '\.zip$' -and -not $sevenZip) { Expand-Archive -LiteralPath $Path -DestinationPath $Destination; return }
    if (-not $sevenZip) { throw "7-Zip is needed to extract $Path" }
    & $sevenZip x -y -bso0 -bsp0 "-o$Destination" -- $Path | Out-Null
    if ($LASTEXITCODE) { throw "7-Zip failed ($LASTEXITCODE) on $Path" }
}

function Resolve-DataRoot([string]$Path, [string]$Name) {
    $item = Get-Item $Path
    if (-not $item.PSIsContainer) { Expand-Package $item.FullName (Join-Path $Out $Name); $Path = Join-Path $Out $Name }
    $dll = Get-ChildItem $Path -Recurse -Filter OSFUI.dll | Where-Object { $_.Directory.Name -eq 'Plugins' } | Select-Object -First 1
    if (-not $dll) { throw "No SFSE/Plugins/OSFUI.dll under $Path" }
    return $dll.Directory.Parent.Parent.FullName
}

# Candidate and baseline OSF UI builds.
$candidateData = Resolve-DataRoot $Candidate 'candidate'
Write-Host "Candidate: $candidateData"
$baselineSrc = $null
if ($BaselineRef) {
    $baselineSrc = Join-Path $Out 'baseline-src'
    New-Item -ItemType Directory $baselineSrc | Out-Null
    $paths = @('data/Scripts/Source/OSFUI.psc', 'tools/webview2_host/scripts', 'web/osfui.js', 'src/Compat/V1')
    git cat-file -e "${BaselineRef}:tools/browser_shared/bridge-core.js" 2>$null
    if ($LASTEXITCODE -eq 0) { $paths += 'tools/browser_shared/bridge-core.js' }  # absent before 2.1
    git archive --format=tar $BaselineRef -- @paths | tar -x -C $baselineSrc
    if ($LASTEXITCODE) { throw "git archive $BaselineRef failed" }
}

# Dependent mods: extracted folders are read in place through junctions; archives are extracted.
$modsDir = Join-Path $Out 'mods'
New-Item -ItemType Directory $modsDir | Out-Null
foreach ($item in Get-ChildItem $Mods) {
    if ($item.PSIsContainer) {
        New-Item -ItemType Junction -Path (Join-Path $modsDir $item.Name) -Target $item.FullName | Out-Null
    } elseif ($item.Extension -in '.zip', '.7z', '.rar') {
        $target = Join-Path $modsDir $item.BaseName
        Expand-Package $item.FullName $target
        $meta = "$($item.FullName).meta"
        if ((Test-Path $meta) -and -not (Test-Path "$target/meta.ini")) {
            $id = Select-String -Path $meta -Pattern '^modID=(\d+)' | Select-Object -First 1
            if ($id) { "[General]`nmodid=$($id.Matches[0].Groups[1].Value)" | Set-Content "$target/meta.ini" -Encoding utf8 }
        }
    }
}

# 1. Static checks and the merged Data folder.
$static = @('-I', 'tests/consumers/check_consumers.py', '--mods', $modsDir, '--src', $repo,
    '--dll', "$candidateData/SFSE/Plugins/OSFUI.dll", '--report', "$Out/static.json",
    '--stage', "$Out/stage", '--shared-from', $candidateData)
if ($baselineSrc) { $static += @('--baseline-src', $baselineSrc) }
& $python @static 2>&1 | Tee-Object "$Out/static.log"

# Deep behavior tests for consumers that have one: they run the mod's own page code against the
# candidate's bridge scripts in Node (tests/native/*_consumer_web_tests.cjs).
$deep = @{ 17392 = 'OSFUI_AISS_ROOT'; 18251 = 'OSFUI_SSSE_ROOT' }
$report = Get-Content "$Out/static.json" -Raw | ConvertFrom-Json
foreach ($mod in $report.mods) {
    if ($mod.nexus -and $deep.ContainsKey([int]$mod.nexus.nexusId)) { Set-Item "Env:$($deep[[int]$mod.nexus.nexusId])" $mod.root }
}
if ($env:OSFUI_AISS_ROOT -or $env:OSFUI_SSSE_ROOT) {
    Write-Host "`nDeep consumer tests"
    node --test --test-reporter=tap tests/native/aiss_consumer_web_tests.cjs tests/native/ssse_consumer_web_tests.cjs 2>&1 | Tee-Object "$Out/deep.log" |
        Select-String -Pattern '^(not )?ok |^# (pass|fail|skipped) '
    Remove-Item Env:OSFUI_AISS_ROOT, Env:OSFUI_SSSE_ROOT -ErrorAction SilentlyContinue
}

# 2-3. Discovery and runtime through the plugin's parsers and the real browser host.
xmake build -P . osfui-consumer-mods-tests 2>&1 | Out-File "$Out/build.log"
if ($LASTEXITCODE) { throw "Building osfui-consumer-mods-tests failed; see $Out/build.log" }
$test = Get-ChildItem build/windows -Recurse -Filter osfui-consumer-mods-tests.exe | Sort-Object LastWriteTime | Select-Object -Last 1
function Invoke-Runtime([string]$Data, [string]$HostPath, [string]$Report) {
    $env:OSFUI_CONSUMER_DATA = $Data
    $env:OSFUI_CONSUMER_HOST = if ($SkipRuntime) { '' } else { $HostPath }
    $env:OSFUI_CONSUMER_REPORT = $Report
    $env:OSFUI_CONSUMER_SECONDS = "$Seconds"
    try { & $test.FullName 2>&1 | Tee-Object ([IO.Path]::ChangeExtension($Report, '.log')) }
    finally { Remove-Item Env:OSFUI_CONSUMER_* }
}
$candidateHost = if ($HostExe) { (Resolve-Path $HostExe).Path } else { "$candidateData/SFSE/Plugins/OSF/UI/bin/osfui_webview2_host.exe" }
if (-not $SkipRuntime -and -not (Test-Path $candidateHost)) { throw "No browser host at $candidateHost; pass -HostExe (CEF: build/cef-host/runtime/osfui_cef_host.exe)." }
Write-Host "`nRuntime (candidate): $candidateHost"
Invoke-Runtime "$Out/stage" $candidateHost "$Out/runtime.json"

if ($BaselinePackage -and -not $SkipRuntime) {
    $baselineData = Resolve-DataRoot $BaselinePackage 'baseline'
    & $python -I tests/consumers/check_consumers.py --mods $modsDir --report "$Out/static.json" --stage "$Out/stage-baseline" --shared-from $baselineData --stage-only
    Write-Host "`nRuntime (baseline): $baselineData"
    Invoke-Runtime "$Out/stage-baseline" "$baselineData/SFSE/Plugins/OSF/UI/bin/osfui_webview2_host.exe" "$Out/runtime-baseline.json"
}

Write-Host ''
$summary = @('-I', 'tests/consumers/summarize.py', $Out) + @(if ($SelfTest) { '--selftest' })
& $python @summary
$code = $LASTEXITCODE
Write-Host "`nResults: $Out"
exit $code
