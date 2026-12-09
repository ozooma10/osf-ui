# OSF UI 2.1.0 & OSF Settings 1.2.0 release record — December 8, 2026

Both OSF UI 2.1.0 editions were rebuilt from clean source `014b4fa4` with post-`dfa5d50e` lifecycle, pacing, stability, FocusMenu ABI/refcount, hook teardown order, and WebView2 teardown re-entrancy fixes and passed full desktop, binary-contract, and package verification. Coordinated in-game validation previously passed on `dfa5d50e` with OSF Settings 1.2.0 (`d8bd3634`) on Starfield 1.16.244.0 (stock graphics); **in-game re-validation of the `014b4fa4` archives is still pending before publication**. Publish **OSF Settings 1.2.0** before or alongside **OSF UI 2.1.0**.

## Current release packages (`014b4fa4`)

| Package | Bytes | Source commit | ZIP SHA-256 |
| --- | ---: | --- | --- |
| `OSF-UI-v2.1.0-webview2.zip` | 1,514,773 | `014b4fa4` | `94012ABF552C31BC26664E99B2E3C455955DDFF6A01BB7BEBD28DD38CAD6381A` |
| `OSF-UI-v2.1.0-cef.zip` | 185,333,313 | `014b4fa4` | `D85760FEC544C4CFB2CBA1E470C326A32938A88AFE406E853C848DE693FC7DCD` |
| `OSFSettings-1.2.0.zip` | 850,678 | `d8bd3634` | `2D63165604AF1BC70412313742B98E91D616C29BA70BE9CFA2690EB5587E4C32` |

Both UI archives were built from clean source `014b4fa4195026294ed0d09bdd996095075cd284` via `tools/package.ps1 -Backend both -Tag '' -RequireClean -OutDir dist/2.1.0-014b4fa4`, passed `tests/package/test-package.ps1` (including 55 compiled Papyrus Global Native signatures and modern/legacy export contracts) and `tests/package/backend_payload_tests.ps1` (10/10 negative package rejection checks), and contain byte-identical scripts and shared assets (`Scripts/OSFUI.pex` SHA-256 `b540f45db27768f1f785db79d2fd9e7b7bfe94c270f5449c3402e8583b7ef8a0`). The UI ZIPs, manifests, and checksums are in `dist/2.1.0-014b4fa4/`.

Both editions require SFSE, Address Library, and OSF Settings 1.2.0 or a compatible newer release. WebView2 also requires the Microsoft Edge WebView2 Evergreen Runtime; CEF bundles its runtime.

The final OSF Settings 1.2.0 archive, checksum, manifest, private symbols (`symbols/OSFSettings.pdb`), and release record are in the sibling `Artifacts/OSF Settings/1.2.0-d8bd3634/` directory. Built from clean source `d8bd363480609a859fbc7612fb7c78e4be8ea151` (`windows/x64/releasedbg; test_harness=n`), `OSFSettings.dll` SHA-256 `1A4AF02ECAC1B8783F013C7F14C2BB2A5328438C677BEF27CD4A11345351F59A`, passing archive validation (10 payload files) and simulated reinstall checks (all 8 sentinels preserved).

## Validation results

| Validation | Revision | Result |
| --- | --- | --- |
| OSF UI desktop native, JS & profiling tests | `014b4fa4` | **81/81 native scenarios** (including FocusMenu ABI, hook teardown order, and WebView2 churn/teardown suites), **31/31 local JS tests** (2 external AISS/SSSE fixtures skipped), **19/19 profiling tests**, and **10/10 package rejection checks** passed; all 4 backend/world-views build matrix combinations plus `OSF UI - World Screens` and `profile_trace=y` built warning-free |
| Packaged UI in-game validation | `014b4fa4` | **Pending** — re-run in-game acceptance on the rebuilt `014b4fa4` archives before publishing |
| Packaged UI with production Settings (prior candidate) | `dfa5d50e` | **603/603 assertions passed** across nine WebView2 and CEF runs |
| Developer mode first open and F11 (prior candidate) | `dfa5d50e` | **33/33 on each edition**, including restarts |
| Settings native and preview tests | `d8bd3634` | **25/25 suites passed**, four preview variants, 104 verified screenshots |
| Settings in-game suite | `d8bd3634` | **12/12 supported cases passed** in one run, including both keybinding focus tests |
| Production Settings installs | `d8bd3634` | Clean install, upgrade from 1.1.2, and shared pages with and without the host all passed |

On the prior `dfa5d50e` archives (`dist/2.1.0-dfa5d50e/`), on both editions, **F9 restored a real quicksave before and after rebinding Starcade to F6**. Settings displayed the conflict warning, cleared it after rebinding, and F6 opened Starcade. Japanese covers all 237 UI keys, and missing- and outdated-dependency messages were verified in game at large text size. One WebView2 HUD run failed when a Steam notification covered a test marker; the unchanged rerun passed 88/88, and a separate pixel check verified both markers at their expected locations.

## Documented gaps & publication notes

- **In-game re-validation of `014b4fa4`:** Re-run in-game validation on `dist/2.1.0-014b4fa4/` (following the post-`dfa5d50e` host, input, lifecycle, `WM_INPUT` revert, FocusMenu ABI/refcount, hook teardown order, and WebView2 teardown re-entrancy fixes) before tagging or publishing.
- **Settings interrupted-load recovery:** The 13th Settings in-game case tests recovery from an interrupted engine load. Its fault injection also crashes Starfield 1.16.244.0 with OSF Settings removed, so 13/13 sign-off remains open and recovery from a failed mid-load remains documented as unverified.
- **Unverified environments:** Physical controllers, IME input, Luma/HDR, and frame generation remain unverified.
- **Publication order:** Publish **OSF Settings 1.2.0** before or alongside **OSF UI 2.1.0**, and ensure both public GitHub default branches (`main`) contain the matching release documentation before publishing. See [Publication instructions](nexus/release-2.1-fields.txt).

The [October 22 record](https://github.com/ozooma10/osf-ui/blob/8936f27f57b25c118e0325172c23111683eaae5b/packaging/release-2.1.md), [November 30 record](https://github.com/ozooma10/osf-ui/blob/d876e932261c5564583ff318d0241d1fdc73c883/packaging/release-2.1.md), [December 7 record](https://github.com/ozooma10/osf-ui/blob/081fcdaefaffadeb2f3b2b652a8b6fe3402df477/packaging/release-2.1.md), and [December 8 (`b04a2e26`) record](https://github.com/ozooma10/osf-ui/blob/9594412a1b56571db9c56c7c439d0451f43b9832/packaging/release-2.1.md) preserve earlier archive hashes and investigation history.
