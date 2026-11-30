# Packaged browser acceptance

This suite drives the production OSFUI.dll through a separate SFSE consumer of
the public SDK. No instrumentation is added to the shipped core or browser hosts.
It uses the sibling OSF Test Harness for owned process identity, input, native
console dispatch, private saves/profiles, WGC screenshots, and reports. Read that
repository's AGENTS.md and BACKGROUND.md before running. Interactive tests need
explicit user authorization and an idle, unlocked desktop.

```powershell
pwsh tests/game/Build.ps1
pwsh tests/game/Test-Backend.ps1 -Backend webview2 -Interactive
pwsh tests/game/Test-Backend.ps1 -Backend cef -Interactive
```

`-Package` selects an exact ZIP; the default is the corresponding local RC in
`dist`. For release qualification, pass `-SettingsManifest` with the production
Settings archive manifest. Its archive, payload and production markers are
validated, and the complete exact archive is staged. The acceptance consumer
waits in SFSE Preload for `private_storage.py` to connect to the owned MO2 VFS and
map normal Documents Settings storage to a private copy. PID, process creation,
session marker and mapped reads are verified before production Settings loads.
The runner compares live storage hashes before and after the session and checks
the public Settings API and persisted edits. The interactive synthetic suite also
opens Settings with F10 and checks that closing the menu releases input.

Without that manifest, `-SettingsTestDll` selects an instrumented companion build
so Settings values remain private; installed assets accompany that DLL. Such a
run does not establish production Settings acceptance.
The runner records hashes, checks the selected browser and its loaded payload,
and refuses an existing Starfield session. It closes its own game normally, with
the harness's identity-checked cleanup as a fallback. The run directory retains
the fixture identity, captures and logs. The harness removes its temporary MO2
profile and mod after the owned game exits.
When using an isolated `-HarnessRoot`, the runner also reserves
`-SharedHarnessRoot` (the primary local harness by default) so concurrent test
tasks share its desktop lock. A held lock blocks launch without disturbing its
owner.

Checks cover automatic backend selection despite the obsolete opposite setting,
actual composited pixels, native replies/rejections, blocked networking, keyboard
text/Backspace/Tab/Space, mouse clicks/wheel, native select popups, relative dragging,
focus loss/return, events, retained state across document reload, real Papyrus VM
requests before and after load, legacy ABI 1.8 and web requests/state/events,
repeated menu opens, HUD movement, engine pause ownership, save/load,
owned browser-host termination/recovery, and a bounded animation/bridge soak
(`-SoakSeconds`, default 120). Game screenshots must contain two independent page
markers and should also be visually inspected. Native handlers returning are not
treated as completion of save/load or browser presentation.

Results are under `build/backend-validation/game`. Keep the failed artifacts when
fixing a defect, then run a fresh session. The standalone helper lifecycle and
performance tools live under `tools/profiling`; run those while Starfield is closed.

## Original consumer review

The packaged synthetic suite runs with Developer mode disabled and verifies that
pages have no performance diagnostic API or panel. Its interactive leg also
presses F11 and verifies ordinary page key delivery without enabling diagnostics.
The background CEF suite checks the absence of diagnostics on its runtime views.

`-RealMods -SettingsManifest <manifest>` stages the installed Stock Exchange,
Starcade, AISS and Somatic Camera payloads byte for byte into the private mod,
enables their ESMs only in the private profile, and also isolates Starcade's
Documents state and the legacy `Data/SFSE/Plugins/OSFUI/settings/values` directory.
Legacy values are seeded from copies of the installed payload and MO2 overwrite;
the private VFS mapping also redirects new files and atomic replacements. Shared
overwrite hashes must remain unchanged. It never appends observers to consumer HTML or rebuilds their
DLLs/scripts. This mode waits up to 30 minutes for explicit review (override with
`-ReviewSeconds`, bounded to two hours); it does not
run the synthetic browser suite or infer success from the wait.
The enabled originals include `ImprovedCameraSF.esm`, which supplies Somatic's
invisible headgear. A copied DLL with that ESM disabled is not a valid camera fixture.
Inspect and dismiss original-mod startup prompts before manually checking the
production Settings menu and launcher handoff. The ordinary packaged suite checks
Settings on F10 automatically; original-mod review must record its own menu checks.

Once `review-ready.json` exists, an authorized operator can dot-source
`Review-Context.ps1 -RunPath <run> -Interactive` in another PowerShell session.
That provides the harness's PID/creation-checked input, console and capture
functions plus public API probes. Inspect original UI captures and actual game
state before recording each result. The final `review-complete.json` needs the
matching `session`, `outcome: "passed"`, a nonempty `checked` array, a `limitations`
array and `captures` records (`file`, `sha256`, nonempty `observation`). Failed
checks must use a failed outcome. A command receipt alone is not acceptance.

Cover Settings launcher handoff, edit/rebind callbacks and persistence, F7 Stock
Exchange data/orders/charts/reopens, F8 Companion Log navigation, F9 Starcade
gameplay/persistence and Somatic Camera settings/behavior. Keep missing original
packages and untested workflows explicit. `-ResumeRun <completed-run>` carries
private Settings/Starcade/legacy-provider values and the saved game into a fresh private run for
edition-switch checks; the old run remains intact. Resume waits for a new native
game-load completion before accepting the loaded state. A failed diagnostic run
cannot serve as an accepted switch baseline.

`-SomaticModRoot <extracted-original-Data-folder>` selects a complete, unchanged
downloaded Somatic payload instead of the installed copy, whose INI may contain
personal settings. Record the original archive identity with the review. Every
source file is hashed and checked after copying, and edition switching requires
identical original consumer payloads. This is a fixture choice, not the diagnostic
INI override. Settings edits made through the public API remain private and are
carried forward normally. Document diagnosed consumer limitations in the review;
do not describe an affected consumer workflow as passed merely because framework
delivery works.

`observeHotkey` with `mod`/`key` subscribes non-consuming counters through both
the public Settings provider and the legacy bridge. Compare `providerHotkeys`
and `legacyHotkeys` with the original mod's visible response to locate failures;
the counters themselves do not establish that the mod opened.

The private profile enables Papyrus tracing. The separate test script's
`OSFUIBackendPapyrus.ObserveInventory` records actual player credits for comparison
with Stock Exchange or Starcade transactions; console dispatch alone is not proof
that the observation ran.

For focused diagnosis, `-DiagnosticWithoutUI` omits OSFUI.dll from the private
process, `-DiagnosticSomaticIni <file>` uses an explicitly recorded camera INI,
and `-DiagnosticDisableQuickSaveLoad` disables that one native input handler at
startup in the owned process. These switches require a fresh `-RealMods` run,
never write a ControlMap file, and deliberately cannot pass release acceptance
or become a `-ResumeRun` baseline. They leave the original installed mods intact.
The separate `osfui-backend-test/aiss-layout` view measures computed styles using
an unchanged copy of AISS's stylesheet; it does not alter the original view.

`-Graphics luma` requires a locally installed Luma fixture. Stock results do not
establish Luma/HDR/frame-generation compatibility, physical controller or IME
behavior, every resolution/adapter combination, or operation on another machine
without Evergreen. Those remain separate acceptance checks.

## Background browser checks

For core cache/lifecycle changes, `-BackgroundChecks` supports either edition
with a production `-SettingsManifest` and exact `-Package`. It uses the same
owned harness and private saves, with no desktop input or focus calls. The
LocalAppData OSFUI directory is resolved through a file handle before its
contents are leased. This accounts for inherited app filesystem redirection;
the root stays in place. Game/helpers and browser children must stop before
restoration, and destination collisions fail rather than nesting backups.
Normal profiles, caches and helper copies are restored by hash. Its journal
and private storage remain in the run evidence.
It checks actual HUD pixels, native/Papyrus replies, retained state after reload,
repeated activation, observed save/load, host recovery and a bounded soak.
Keyboard, mouse and audio behavior require separate checks.

```powershell
pwsh tests/game/Test-Backend.ps1 -Backend webview2 -BackgroundChecks `
  -Package <exact-production-package.zip> -SettingsManifest <production-settings-manifest.json>
```

## CEF runtime checks

`-RuntimeChecks` runs a focused CEF suite without desktop input or focus changes.
It requires a production Settings archive and an explicitly generated video:

```powershell
pwsh tests/game/Build-VideoFixture.ps1 -FFmpeg <path-to-ffmpeg.exe>
pwsh tests/game/Build.ps1
pwsh tools/package.ps1 -Backend cef -Tag game-runtime -OutDir build/cef-game/packages
pwsh tests/game/Test-Backend.ps1 -Backend cef -RuntimeChecks `
  -Package build/cef-game/packages/OSF-UI-v2.1.0-game-runtime-cef.zip `
  -SettingsManifest <production-settings-manifest.json> `
  -VideoFixture build/cef-game/fixtures/seek.webm
```

The consumer reads Starfield's D3D12 adapter LUID and compares it with the owned
Chromium GPU process. The page reports its hardware ANGLE renderer. The 20-second
1280x720 VP8 fixture has a moving background and timestamp-specific color patches;
the page checks Range responses and decoded canvas pixels after forward, backward
and near-end seeks, followed by resumed playback. Browser events or `currentTime`
alone cannot pass this check.

Two passive HUDs exercise a slow parser, failed navigation and automatic retry,
missing reveal, and a renderer crash. The runner identifies the sibling's
renderer by its controlled parser CPU loop among the owned helper's children,
then rechecks its PID/creation time before terminating only that process. This
also handles Chromium's spare renderers. Captures decode the healthy HUD's binary frame marker in the
actual game window, requiring distinct rendered frames across each scenario.

After a committed IndexedDB/localStorage/cookie write, the runner closes the game
normally and requires the helper to exit with code zero. A fresh game process
reads the same data. All browser data is private: with the harness lock held and
all Starfield/CEF processes stopped, the runner temporarily renames the original
`%LOCALAPPDATA%/OSFUI/CEF` directory, uses a marked empty test directory, retains
it with the run's evidence, then restores and hash-checks the original directory.
If processes remain, it preserves both directories and reports blocked cleanup.

This scoped suite does not claim keyboard/controller acceptance, every codec,
an additional game GPU, or Luma/HDR/frame-generation coverage. Failed attempts
remain in the artifact directory alongside successful runs.

## Historical acceptance

The earlier CEF runtime probe used package source `3c2b849` and test source
`1248ec7`. Its local run ID is `20261019-073300-298-cef-stock-runtime`.

The October 19 record identifies the exact WebView2 and CEF archives from
`b8b701f`, the production Settings 1.1.2 fixture, and what each game run covered.
[October 19 archive hashes and game results](../../packaging/release-2.1-2026-10-19.md)
