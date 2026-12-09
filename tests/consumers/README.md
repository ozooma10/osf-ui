# Dependent mod compatibility harness

Checks that the Nexus mods which depend on OSF UI still work with a candidate build, before a
release. It needs the mods' own files, which Nexus only serves to a signed-in user. Nothing here
starts Starfield. [consumers.json](consumers.json) is the inventory.

## Run it

1. Download the current main file of each mod in `consumers.json` into one folder. MO2's
   `downloads` folder works as is, `.meta` sidecars included. Already-extracted folders such as
   `MO2\mods\<name>` also work and are read in place. For a translation, also include its base mod.
2. Build the candidate package (`pwsh tools/package.ps1`; the default candidate is
   `build/package/staging/webview2/Data`) or pass `-Candidate <zip or Data folder>`.
3. Run:

```powershell
pwsh tests/consumers/Test-Consumers.ps1 -Mods <folder> -BaselinePackage dist/OSF-UI-v2.0.0.zip
```

Results go to a new `build/consumers/run-<time>` folder. `summary.md` holds the verdict. The
exit code is nonzero when any problem is found. With a baseline, only new failures count:
static failures that the `-BaselineRef` contract (default `v2.0.0`) does not have, and views
that work in the baseline package's browser host but not in the candidate's.
`-SelfTest` runs the harness against [fixtures/selftest](fixtures/selftest). Its known-good and
known-broken views must be classified correctly. Run it after you change the harness.

## What each layer proves

| Layer | Checks | Source |
| --- | --- | --- |
| Static | Each `OSFUI.*` call in the mod's compiled Papyrus is still declared, with a compatible argument count. Each script that registers a receiver defines the callback OSF UI dispatches, with the right parameter types. Each `osfui.*` member that the mod's pages use is still provided by the injected bridge and shared helper. Each plugin entry point (`OSFUI_RequestBridge`/`OSFUI_RequestAPI`) is still exported, and each ABI version found by a heuristic scan is still served by the candidate `OSFUI.dll`. The mod ships no files that overwrite OSF UI's own. | `check_consumers.py`, `pex.py`, `api_surface.cjs` |
| Discovery | Every view manifest (modern and 1.x) is accepted by the plugin's real parser. Its entry file exists. Every 1.x settings schema translates for OSF Settings. Views come from a merged Data folder staged as a mod manager would, translations after their base mod. | `tests/native/consumer_mods_tests.cpp` |
| Runtime | Every discovered view opens in the candidate's real browser host with network access denied. The run records load, uncaught exceptions, console errors and the bridge greeting. The plugin's `ready` reply is simulated. The run lists the endpoints that each page calls. | same test, `OSFUI_CONSUMER_HOST` |
| Deep | When AISS or the Stock Exchange is supplied, the mod's page code runs against the candidate bridge with scripted replies. | `tests/native/*_consumer_web_tests.cjs` |

The harness does not prove the following. Consumer SFSE plugins and Papyrus never run here, so
the following are untested: native vtable calls into the 1.x bridge, Papyrus replies, data that
appears only in game, and input or hotkeys. The `mov ecx, imm32` version scan is only a
heuristic. Confirm an unexpected version in a disassembler. A short in-game pass with the
heaviest consumers is still needed: Starcade, Stock Exchange, SSaW, SomaticCameraSF and OSF Animation 1.4.

## Keep the inventory current

```powershell
python -I tests/consumers/refresh_consumers.py          # report new, updated and removed dependents
python -I tests/consumers/refresh_consumers.py --write  # and update consumers.json
```

The public Nexus GraphQL list and the mod page's "Mods using this mod" list differ. Neither one is
complete, so compare the [mod page](https://www.nexusmods.com/starfield/mods/17711) by hand. Add a
dependent that appears only there with `"listedBy": ["page"]`. Mark a translation or add-on with
`"patchFor": <base nexusId>`.
