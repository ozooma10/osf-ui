# OSF UI 2.1 release candidates — November 30, 2026

Both editions passed background game checks with the final OSF Settings 1.2.0
package on Starfield 1.16.244.0 with stock graphics. Interactive acceptance and
coordinated publication are still open.

## Verified packages

| Package | Bytes | ZIP SHA-256 |
| --- | ---: | --- |
| `OSF-UI-v2.1.0-rc-webview2.zip` | 1,594,859 | `E24A810171A74EA48D3A1EBF04A730ED29B55109842C2E9EC36AB2C33F1C36BF` |
| `OSF-UI-v2.1.0-rc-cef.zip` | 185,296,619 | `6618A3A6686F773A371F503C5B95913609BE74DF42185D60170C0871E782F10B` |
| `OSFSettings-1.2.0.zip` | 793,692 | `E9EC13BBCA70CFBBB0D90D24056CC7595234C05E45E3BD437D997FCE43442623` |

Both UI manifests record clean source `291939b69db081b3acf6338e704eb7127ac94fc5`.
The ZIPs, manifests and checksums are in `dist/2.1.0-rc-291939b6/`.
Both editions require SFSE, Address Library and OSF Settings 1.2.0 or a compatible
newer release. WebView2 also requires Evergreen. CEF bundles its runtime.

The final Settings ZIP and `OSFSettings-1.2.0.manifest.json` are in the workspace's
sibling `Artifacts/OSF Settings/1.2.0/` directory. The manifest records build commit
`1822ecf86d128098a16fea128362516d220bde1a`. The ZIP is byte-identical to Settings
RC1. Every coordinated run verified the loaded `OSFSettings.dll` against its ZIP entry,
SHA-256 `ACA02BB2E525B64D826AA18A0B116BCA251E2A22DC04B02DCA881D653ADBBE75`.

## Background results

| Final package pairing | Assertions passed | In-game coverage |
| --- | ---: | --- |
| WebView2 + Settings | 88/88 | Visible HUD pixels, native and Papyrus calls, retained state across reloads, repeated opens, save/load and browser-host recovery |
| CEF + Settings | 88/88 | Same checks as WebView2 |
| CEF + Settings, runtime suite | 71/71 | GPU adapter, decoded video seeks, view isolation and recovery, browser storage across a game restart |

Both editions acquired the production Settings API and persisted an edit in
private storage. All three runs used disposable MO2 profiles, restored the original
storage and finished without evidence warnings. The game report paths and loaded
DLL hashes are recorded in
`build/coordinated-291939b6-settings-1.2.0-20261130-222301/coordinated-release-verification.json`.

Each standalone browser passed 24/24 first-frame checks across six cold starts
and 18 reopens at 1080p and 1440p, with clean shutdowns. The WebView2 regression
test failed two assertions with the old behavior and passed with the fix.
These desktop results are in `build/first-paint-rc-20261130/release-verification.json`.
That receipt's game runs used an earlier Settings archive. The table above uses the
later runs with the final ZIP.

Settings passed all 24 native suites, package validation and the reinstall check.
Separate production runs on the byte-identical RC1 verified a clean install,
opening Settings via F10 and Pause, preservation of values, bindings and launcher
history on upgrade from 1.1.2, and theme and slider persistence after restart.
The Settings reports are indexed in the sibling artifact directory at
`Artifacts/OSF Settings/1.2.0-rc1-1822ecf/RELEASE_RECORD.md`.

## Remaining acceptance and publication

- On both editions, verify keyboard and mouse input and focus loss and return.
  Launch an original consumer mod from Settings, check the handoff with Accept
  held, then close the mod's menu and verify that input returns to the game.
- Verify F11 before and after changing Developer mode. With the default setting,
  F11 should reach the page. After enabling Developer mode and restarting, F11
  should toggle diagnostics. After disabling it and restarting again, diagnostics
  should be unavailable. The packaged acceptance guide is
  `scenarios/OSFUIBackend/README.md` in the private sibling OSF Test Harness.
- The full instrumented Settings game suite still lacks a complete pass on this
  candidate. Physical controller input and recovery from an engine load failure
  remain documented Settings limitations. The stock-graphics runs also leave
  Luma/HDR, frame generation and IME input unverified.
- Publish Settings 1.2.0 before or alongside UI 2.1. At verification, the public
  Settings release was 1.1.2. Use the Settings build commit above for the tag.
  Settings `dev` at `72d600a` had the identical source tree and submodule pins.
  Publish the matching UI author documentation on the default branch.
  [Publication instructions](nexus/release-2.1-fields.txt)

The [October 22 record](https://github.com/ozooma10/osf-ui/blob/8936f27f57b25c118e0325172c23111683eaae5b/packaging/release-2.1.md)
preserves the earlier archive hashes, source history and CEF first-frame investigation.
