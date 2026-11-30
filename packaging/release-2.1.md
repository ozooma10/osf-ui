# OSF UI 2.1 candidate record — October 22, 2026

Both candidate archives from `f0eba30d` passed packaging and desktop checks.
Game acceptance for those exact archives was still pending on October 22.

Both editions require **OSF Settings 1.2.0 or a compatible newer release**, SFSE,
Address Library, and Starfield 1.16.244.0. WebView2 additionally requires Evergreen;
CEF bundles its runtime. Publication, uploads, and tags are separate actions.

## Source reconciliation

The previously deployed WebView2 helper contained native diagnostics missing from
`dev`. The matching source was preserved in
`6bcbfb23c391edeb263a879c7eaa1ea840ef440c` on
`oz/native-capture-diagnostics`; `dev` incorporated that commit by fast-forward.
It restores the native F11 capture/publication diagnostics and WGC timing guard
to the source used for this release.

The subsequent `9ae09f2e` merge also incorporates the asynchronous WebView2 pipe
writer (`dec8b637`) and temporary test-profile registration (`0249d0e3`). Its
348 Windows pipe checks pass. An initial package attempt crossed that merge and
is retained under `build/release-2.1-20261022/superseded-mixed-revision-attempt/`;
those archives are rejected for release because their source revisions differ.

Release packaging uses `pwsh tools/package.ps1 -Backend both -Tag '' -RequireClean`.
The packager pins HEAD before building and rejects a revision change during
either edition. `-RequireClean` also checks the worktree and submodules and
disallows reusing unverified binaries with `-SkipBuild`.

The earlier tested helper SHA256 is
`9E2684ECC6B7B45C854DC8BDB825681FBB6425D79D52F750FE07948D5E38D3A7`.
Its embedded diagnostic script is compared with the reconciled source, and the
binary is preserved at `build/release-2.1-20261022/previously-tested-webview2-host.exe`.
The older report's statement that these changes were uncommitted predates the
commit above; it is retained as historical evidence.

F11 remains gated by the startup Developer mode setting, which defaults to false.
Neither backend injects the diagnostic script outside Developer mode. WebView2
also rejects direct native diagnostic requests outside Developer mode and from
remote content. With F11 off, the sampler is stopped. The WGC timing guard is a
normal rendering fix and is independent of diagnostic sampling.

## Candidate verification

Both archives were rebuilt from the same clean source revision,
`f0eba30daf3c2d40e665dadcf4473aae4a77bbcd`, including the CEF first-frame fix.
Their adjacent `.zip.manifest.json`
files record `sourceDirty: false` and the per-file hashes. Later documentation
updates do not change the source revision of these binaries.

| Archive in `dist/` | Bytes | SHA256 |
| --- | ---: | --- |
| `OSF-UI-v2.1.0-webview2.zip` | 1,580,159 | `CB5026E5DD99BDAF0295624ABB864E29BD6EC7BC586A986DECFAB5E08AF1BCEE` |
| `OSF-UI-v2.1.0-cef.zip` | 185,283,398 | `3B0DA287E26F26265769BD95DD14B6C957EA895C6C34791DBF139BEF6F4CCA03` |

The superseded `62146ae5` candidates and their manifests/checksums are retained
in `build/cef-first-frame-20261022/previous-candidates/`. The current CEF archive's
bootstrap, host DLL and Chromium DLL match the binaries from the passing desktop
checks below. The host DLL SHA256 is
`01481AD38849CAAB05CB471B737FFF79AA338AF45B12EF873F601CF8563CE82E`.

Both release builds and package checks passed: exclusive backend payload,
55 Papyrus natives, matching shared scripts/assets, default-off Developer mode,
no PDBs, and verified ZIP payload hashes. All 10 package rejection checks passed.
The native/Papyrus game acceptance consumer also built successfully.

The production OSF Settings 1.2.0 acceptance dependency was built from clean source
`a8e3226c74a3fc7e04b458637691054887507573` with `test_harness=n`. Its archive is
`OSFSettings-1.2.0-osfui-2.1-acceptance.zip`, SHA256
`B3EEECF17AAF77B06DA4E8464538AEB5F571C90D20BA2A750A8544762FBCA2DF`.
The exact manifest path is retained in
`build/release-2.1-20261022/settings-manifest-path.txt`.

Earlier checks on `62146ae5` passed: 39 portable native suites, all 20 CEF lifecycle
scenarios, 51 Windows capture-timing checks, 30 capture-counter checks, 34 direct
native diagnostic-gate checks, and 34 JavaScript tests. Two optional original-mod
fixture tests were skipped; Windows denied creation of a symlink for one escape
check. Test logs are under `build/release-2.1-20261022/`. Game fixtures now assert
that the diagnostic API/panel is absent outside Developer mode; the interactive
suite also verifies that F11 reaches the page without enabling it.

### Desktop first-frame diagnostic

The earlier candidate helpers were tested at 2560×1440 with Developer mode off. WebView2
passed all three cold-open cycles and clean shutdown. **CEF failed** the strict
probe in `cold_second_1`: the first frame of epoch 2 was transparent
`[0, 0, 0, 0]`. Its normal shutdown passed. Evidence is retained under
`build/release-2.1-20261022/cold-open/`, including source and binary hashes.

Investigation found that CEF's composition loop allowed publication with zero
ready layers while a requested view awaited its reveal paint. The output target
was cleared to transparent and sent as `complete: false`. The fix retains pending
work until at least one view is ready. Healthy views can still publish partial
frames while a sibling loads or fails; valid transparent views are not rejected.
The composition code is shared directly with a native regression test.

All 19 composition checks pass; removing the new guard makes the regression
test fail. The existing 45 scheduler/reveal checks and benchmark marker test
also pass. The cold-open probe now checks startup as well as all three reopen
cycles, recording the first frame's completion flag, serial, marker and pixel.

The isolated desktop comparison confirms the fix. The old candidate fails in
`build/cef-first-frame-20261022/before-isolated/` with a transparent, incomplete
first startup frame. The rebuilt helper passes all **24 first frames** (six
startups and 18 reopens) across three fresh sessions each at 1920×1080 and
2560×1440, with clean shutdowns. Evidence and first-frame screenshots are in
`build/cef-first-frame-20261022/after-corrected/`. The 1440p first-reopen capture
was also visually inspected and contains the expected menu and marker.

The real CEF view-isolation suite passes in
`build/cef-first-frame-20261022/isolation/`: healthy-view output continues during
slow loading, pending-message overflow, failed navigation, missed reveal, and a
renderer crash. Recovery restores complete compositions; normal shutdown passes.

### Outstanding game checks for these archives

The desktop probe covered browser output. The October 22 game run stopped
before launch, leaving the Settings handshake and the following checks open.
[Desktop benchmark scope](../tools/profiling/backend-bench/README.md)

- Test the exact candidate ZIPs with the production OSF Settings 1.2.0 manifest.
  Cover both editions' input, focus, save/load, launcher handoff and cold opens,
  browser recovery, and the default-off F11 assertions. Record actual captures
  and outcomes using [the packaged acceptance guide](../tests/game/README.md).
- Run the focused CEF background runtime checks before publication. The
  standalone cold-open and view-isolation checks above have passed.
- Verify Developer mode after a restart: F11 opens/closes diagnostics, and
  turning Developer mode off followed by another restart removes them.
- Review the original consumer workflows and any supported Luma/HDR/controller
  configurations. Existing historical results do not qualify these binaries.
- If runtime source changes before release, rebuild both editions from one
  clean revision, update these hashes, and test the new archives.

The exact Settings manifest path is saved in the receipt above. For the synthetic
interactive runs, supply it and the explicit package paths (the runner otherwise
defaults to RC filenames):

```powershell
$settingsManifest = Get-Content build/release-2.1-20261022/settings-manifest-path.txt
pwsh tests/game/Test-Backend.ps1 -Backend webview2 -Interactive -Package dist/OSF-UI-v2.1.0-webview2.zip -SettingsManifest $settingsManifest
pwsh tests/game/Test-Backend.ps1 -Backend cef -Interactive -Package dist/OSF-UI-v2.1.0-cef.zip -SettingsManifest $settingsManifest
pwsh tests/game/Test-Backend.ps1 -Backend cef -RuntimeChecks -Package dist/OSF-UI-v2.1.0-cef.zip -SettingsManifest $settingsManifest -VideoFixture build/release-2.1-20261022/seek.webm
```

The retained video is a generated 20-second VP8 fixture, SHA256
`68209FE14091FE6427FD1686442F2D66838B33FDB02822A020FAD872010C4BEA`.

The [October 19 game results](release-2.1-2026-10-19.md) apply to the earlier
`b8b701f` archives and their OSF Settings 1.1.2 fixture.
