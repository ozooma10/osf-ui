# OSF UI 2.1.1 release record — December 11, 2026

Both OSF UI 2.1.1 editions were rebuilt from clean source `61c42c3e` and published to the GitHub release [`v2.1.1`](https://github.com/ozooma10/osf-ui/releases/tag/v2.1.1) on December 11, updating the `d5313583` archives to require OSF Settings 1.3.1+. The `v2.1.1` tag points at `61c42c3e`. On top of the `v2.1.0` tag (`727b4853`), 2.1.1 adds the Wine/Proton shared-memory frame ring for the CEF host, the last-row shared-memory copy bounds fix, the default-adapter fallback for multi-GPU Proton setups, Papyrus native re-binding and registration cleanup on `GameVM` reconstruction with load suspension kept across it, browser-host protocol 10, and the OSF Settings `1.3.1` dependency floor. **In-game acceptance has not been recorded for the `61c42c3e` archives.**

## Current release packages (`61c42c3e`)

| Package | Bytes | Source commit | ZIP SHA-256 |
| --- | ---: | --- | --- |
| `OSF-UI-v2.1.1-webview2.zip` | 1,533,262 | `61c42c3e` | `721C6D5087B8D1B7DAC7A5C49FB5CC5AC848526618D5E642C661031C71694461` |
| `OSF-UI-v2.1.1-cef.zip` | 185,351,920 | `61c42c3e` | `4254488E91D4F898E339FE8E054DF6F7D2C789E08E5AD1F1756B0A5035009926` |

Both archives were built from clean source `61c42c3e5ca60fe5cd73bce26b68f826dee4079c` via `tools/package.ps1 -Backend both -Tag '' -RequireClean -OutDir dist/2.1.1-61c42c3e` and contain byte-identical scripts and shared assets (`Scripts/OSFUI.pex` SHA-256 `2bcbd6f4a4aebe97dfddb6d0be9886842ac33d4188432338cc7637897e3fb7e2`). The ZIPs, manifests, and checksums are in `dist/2.1.1-61c42c3e/`.

Both editions require SFSE, Address Library, and OSF Settings 1.3.1 or a compatible newer release. WebView2 also requires the Microsoft Edge WebView2 Evergreen Runtime; CEF bundles its runtime and is the edition for Linux/Proton and Steam Deck.

## 2.1.1 validation results

| Validation | Revision | Result |
| --- | --- | --- |
| Package ownership and compiled binary contracts (`tests/package/test-package.ps1`) | `61c42c3e` | Passed on both editions, including 59 compiled Papyrus Global Native signatures and modern/legacy export contracts |
| Package rejection checks (`tests/package/backend_payload_tests.ps1`) | `61c42c3e` | **10/10** passed |
| Desktop native tests (`xmake test`) | `61c42c3e` | **82/82** passed |
| Web tests (`node --test tests/native/*.cjs extensions/world-screens/tests/*.mjs`) | `61c42c3e` | **31/31** passed; the 2 AISS/Stock Exchange tests that need externally installed mods were skipped |
| Packaged UI in-game acceptance | `61c42c3e` | Not recorded |
| Dependent Nexus mods (`tests/consumers`) | `61c42c3e` | Not rerun for 2.1.1 |

The Linux/Proton shared-memory path, physical controllers, IME input, Luma/HDR, and frame generation have no recorded in-game verification for these archives.

# OSF UI 2.1.0 & OSF Settings 1.2.0 release record — December 9, 2026

The remainder of this file is the 2.1.0 record, kept unchanged.

Both OSF UI 2.1.0 editions were rebuilt from clean source `cab79f05`, which adds the restored 1.x Papyrus settings getters (`OSFUI.GetBool`, `GetInt`, `GetFloat`, `GetString`, read from OSF Settings) to `014b4fa4`'s post-`dfa5d50e` lifecycle, pacing, stability, FocusMenu ABI/refcount, hook teardown order, and WebView2 teardown re-entrancy fixes, and passed full desktop, binary-contract, package, and dependent-mod verification. **In-game acceptance passed on the `cab79f05` archives** (all seven WebView2 and CEF cases, December 9) with OSF Settings 1.2.0 (`d8bd3634`) on Starfield 1.16.244.0 (stock graphics). Publish **OSF Settings 1.2.0** before or alongside **OSF UI 2.1.0**.

## Current release packages (`cab79f05`)

| Package | Bytes | Source commit | ZIP SHA-256 |
| --- | ---: | --- | --- |
| `OSF-UI-v2.1.0-webview2.zip` | 1,519,894 | `cab79f05` | `69C566AF89EB74BAADDE7161EE49D7FE2ED619618D782E88FED5C59DE8DBBA68` |
| `OSF-UI-v2.1.0-cef.zip` | 185,338,375 | `cab79f05` | `E7AAB7AD58B33694F7F53FE825B15686611EEFCF9EA76F4340CC1EB378C2F76B` |
| `OSFSettings-1.2.0.zip` | 850,678 | `d8bd3634` | `2D63165604AF1BC70412313742B98E91D616C29BA70BE9CFA2690EB5587E4C32` |

Both UI archives were built from clean source `cab79f05c47945d872780a41c07fe4f8bc13e0c2` via `tools/package.ps1 -Backend both -Tag '' -RequireClean -OutDir dist/2.1.0-cab79f05`, passed `tests/package/test-package.ps1` (including 59 compiled Papyrus Global Native signatures and modern/legacy export contracts) and `tests/package/backend_payload_tests.ps1` (10/10 negative package rejection checks), and contain byte-identical scripts and shared assets (`Scripts/OSFUI.pex` SHA-256 `d7d2e20561df684e8c18b32ce2fabd9e912f2ec5b852cfe2db78e51c1d3cdef2`). The UI ZIPs, manifests, and checksums are in `dist/2.1.0-cab79f05/`.

Both editions require SFSE, Address Library, and OSF Settings 1.2.0 or a compatible newer release. WebView2 also requires the Microsoft Edge WebView2 Evergreen Runtime; CEF bundles its runtime.

The final OSF Settings 1.2.0 archive, checksum, manifest, private symbols (`symbols/OSFSettings.pdb`), and release record are in the sibling `Artifacts/OSF Settings/1.2.0-d8bd3634/` directory. Built from clean source `d8bd363480609a859fbc7612fb7c78e4be8ea151` (`windows/x64/releasedbg; test_harness=n`), `OSFSettings.dll` SHA-256 `1A4AF02ECAC1B8783F013C7F14C2BB2A5328438C677BEF27CD4A11345351F59A`, passing archive validation (10 payload files) and simulated reinstall checks (all 8 sentinels preserved).

## Validation results

| Validation | Revision | Result |
| --- | --- | --- |
| OSF UI desktop native tests & package checks | `cab79f05` | **82/82 native scenarios** (adds the dependent-mod suite; legacy Papyrus suite covers the restored getters) and **10/10 package rejection checks** passed |
| Dependent Nexus mods (`tests/consumers`) | `cab79f05` package | All **19** publicly available OSF UI dependents: **17/17 views** load and greet the bridge (**41/41 checks**) in the packaged WebView2 host and in v2.0.0, AISS/Stock Exchange page tests pass, and no static contract findings remain |
| OSF UI desktop native, JS & profiling tests (prior build) | `014b4fa4` | **81/81 native scenarios**, **31/31 local JS tests** (2 external AISS/SSSE fixtures skipped), **19/19 profiling tests**; all 4 backend/world-views build matrix combinations plus `OSF UI - World Screens` and `profile_trace=y` built warning-free |
| Packaged UI in-game acceptance | `cab79f05` | **All 7 cases passed** on Starfield 1.16.244.0 (stock graphics) with OSF Settings 1.2.0-rc (`d8bd3634`): WebView2 interactive **114/114**, CEF interactive **116/116**, background **88/88** on each edition, CEF runtime **71/71** (GPU adapter, decoded video seeks, view isolation/recovery, storage across exit), and Developer mode/F11 across restarts **33/33** on each edition; screenshots visually inspected |
| Packaged UI with production Settings (prior candidate) | `dfa5d50e` | **603/603 assertions passed** across nine WebView2 and CEF runs |
| Developer mode first open and F11 (prior candidate) | `dfa5d50e` | **33/33 on each edition**, including restarts |
| Settings native and preview tests | `d8bd3634` | **25/25 suites passed**, four preview variants, 104 verified screenshots |
| Settings in-game suite | `d8bd3634` | **12/12 supported cases passed** in one run, including both keybinding focus tests |
| Production Settings installs | `d8bd3634` | Clean install, upgrade from 1.1.2, and shared pages with and without the host all passed |

On the prior `dfa5d50e` archives (`dist/2.1.0-dfa5d50e/`), on both editions, **F9 restored a real quicksave before and after rebinding Starcade to F6**. Settings displayed the conflict warning, cleared it after rebinding, and F6 opened Starcade. Japanese covers all 237 UI keys, and missing- and outdated-dependency messages were verified in game at large text size. One WebView2 HUD run failed when a Steam notification covered a test marker; the unchanged rerun passed 88/88, and a separate pixel check verified both markers at their expected locations.

## Documented gaps & publication notes

- **In-game acceptance of `cab79f05` (December 9):** Evidence is in `Artifacts/Release-validation/20261209-cab79f05/` and the harness `artifacts/OSFUIBackend/20261209-16*` runs. Four launches were blocked by the test environment, not OSF UI, and were rerun clean: one CEF interactive run because Windows denied the game foreground focus while the desktop was in use, and three CEF startups because the harness storage controller (`private_storage.py`) exits on a transient access-denied read of `storage-ready.json`. That harness race remains unfixed. The runs used the OSF Settings 1.2.0-rc archive (SHA-256 `9112AE13…`, `OSFSettings.dll` `33673bc0…`) built from the same `d8bd3634` source as the final 1.2.0 archive listed above.
- **Settings interrupted-load recovery:** The 13th Settings in-game case tests recovery from an interrupted engine load. Its fault injection also crashes Starfield 1.16.244.0 with OSF Settings removed, so 13/13 sign-off remains open and recovery from a failed mid-load remains documented as unverified.
- **Unverified environments:** Physical controllers, IME input, Luma/HDR, and frame generation remain unverified.
- **Publication order:** Publish **OSF Settings 1.2.0** before or alongside **OSF UI 2.1.0**, and ensure both public GitHub default branches (`main`) contain the matching release documentation before publishing. See [Publication instructions](nexus/release-2.1-fields.txt).

The [October 22 record](https://github.com/ozooma10/osf-ui/blob/8936f27f57b25c118e0325172c23111683eaae5b/packaging/release-2.1.md), [November 30 record](https://github.com/ozooma10/osf-ui/blob/d876e932261c5564583ff318d0241d1fdc73c883/packaging/release-2.1.md), [December 7 record](https://github.com/ozooma10/osf-ui/blob/081fcdaefaffadeb2f3b2b652a8b6fe3402df477/packaging/release-2.1.md), [December 8 (`b04a2e26`) record](https://github.com/ozooma10/osf-ui/blob/9594412a1b56571db9c56c7c439d0451f43b9832/packaging/release-2.1.md), and [December 8 (`014b4fa4`) record](https://github.com/ozooma10/osf-ui/blob/224a6b2de76899c44a232840f566f08c1ee61c16/packaging/release-2.1.md) preserve earlier archive hashes and investigation history.
