# OSF UI 2.1.0 & OSF Settings 1.2.0 release record — December 7, 2026

Both OSF UI 2.1.0 editions and OSF Settings 1.2.0 passed coordinated in-game validation on Starfield 1.16.244.0 with stock graphics. Publish **OSF Settings 1.2.0** before or alongside **OSF UI 2.1.0**.

## Verified final packages

| Package | Bytes | Source commit | ZIP SHA-256 |
| --- | ---: | --- | --- |
| `OSF-UI-v2.1.0-webview2.zip` | 1,508,156 | `dfa5d50e` | `099D5201366B07368BBC56F08434512E0C26D449921756DB34BEE8C9D873BB3C` |
| `OSF-UI-v2.1.0-cef.zip` | 185,331,290 | `dfa5d50e` | `BDCB949DBC3195E42E0F2CDA03D68F1E6BF899EC66993F44E9CED84C79182D56` |
| `OSFSettings-1.2.0.zip` | 850,678 | `d8bd3634` | `2D63165604AF1BC70412313742B98E91D616C29BA70BE9CFA2690EB5587E4C32` |

Both UI archives were built from clean source `dfa5d50e85801d040560ab2f99de125ba7156b26` via `tools/package.ps1 -Backend both -Tag '' -RequireClean`, passed `tests/package/test-package.ps1` (including 55 compiled Papyrus Global Native signatures and modern/legacy export contracts), and contain byte-identical scripts and shared assets (`Scripts/OSFUI.pex` SHA-256 `607b408fc39ae0daecd7a55993018c477c59e045a9c38808f4d16fd58af53e6b`). The UI ZIPs, manifests, checksums, and release notes are in `dist/2.1.0-dfa5d50e/`.

Both editions require SFSE, Address Library, and OSF Settings 1.2.0 or a compatible newer release. WebView2 also requires the Microsoft Edge WebView2 Evergreen Runtime; CEF bundles its runtime.

The final OSF Settings 1.2.0 archive, checksum, manifest, private symbols (`symbols/OSFSettings.pdb`), and release record are in the sibling `Artifacts/OSF Settings/1.2.0-d8bd3634/` directory. Built from clean source `d8bd363480609a859fbc7612fb7c78e4be8ea151` (`windows/x64/releasedbg; test_harness=n`), `OSFSettings.dll` SHA-256 `1A4AF02ECAC1B8783F013C7F14C2BB2A5328438C677BEF27CD4A11345351F59A`, passing archive validation (10 payload files) and simulated reinstall checks (all 8 sentinels preserved).

## Validation results

| Validation | Result |
| --- | --- |
| Packaged UI with production Settings | **603/603 assertions passed** across nine WebView2 and CEF runs |
| Developer mode first open and F11 | **33/33 on each edition**, including restarts |
| OSF UI desktop native & JS tests | **77/77 native suites** and **31/31 JS tests** passed; all 4 backend/world-views build matrix combinations warning-free |
| Settings native and preview tests | **25/25 suites passed**, four preview variants, 104 verified screenshots |
| Settings in-game suite | **12/12 supported cases passed** in one run, including both keybinding focus tests |
| Production Settings installs | Clean install, upgrade from 1.1.2, and shared pages with and without the host all passed |

On both editions, **F9 restored a real quicksave before and after rebinding Starcade to F6**. Settings displayed the conflict warning, cleared it after rebinding, and F6 opened Starcade. Japanese covers all 237 UI keys, and missing- and outdated-dependency messages were verified in game at large text size. One WebView2 HUD run failed when a Steam notification covered a test marker; the unchanged rerun passed 88/88, and a separate pixel check verified both markers at their expected locations.

## Documented gaps & publication notes

- **Settings interrupted-load recovery:** The 13th Settings in-game case tests recovery from an interrupted engine load. Its fault injection also crashes Starfield 1.16.244.0 with OSF Settings removed, so 13/13 sign-off remains open and recovery from a failed mid-load remains documented as unverified.
- **Unverified environments:** Physical controllers, IME input, Luma/HDR, and frame generation remain unverified.
- **Publication order:** Publish **OSF Settings 1.2.0** before or alongside **OSF UI 2.1.0**, and ensure both public GitHub default branches (`main`) contain the matching release documentation before publishing. See [Publication instructions](nexus/release-2.1-fields.txt).

The [October 22 record](https://github.com/ozooma10/osf-ui/blob/8936f27f57b25c118e0325172c23111683eaae5b/packaging/release-2.1.md) and [November 30 record](https://github.com/ozooma10/osf-ui/blob/d876e932261c5564583ff318d0241d1fdc73c883/packaging/release-2.1.md) preserve earlier RC archive hashes and investigation history.
