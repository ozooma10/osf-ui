# OSF UI

A web view framework for Starfield.

OSF UI **2.1.0** supports 2 different backends, WebView2 and CEF. See [Runtime](#runtime) for edition requirements.

**Making a mod with OSF UI? Start with the [authoring guide](docs/authoring.md).**

| Reference | Use it to |
| --- | --- |
| [osfui.d.ts](sdk/osfui.d.ts) | Call `send`, `request`, `on`, and `state` from a page |
| [OSFUI.h](sdk/OSFUI.h) | Open views, handle messages, and publish state from C++ (`OSFUI::API::Client` via `OSFUI_RequestAPI`) |
| [OSFUI.psc](data/Scripts/Source/OSFUI.psc) | The same from Papyrus |
| [manifest.schema.json](docs/schema/manifest.schema.json) | Describe a view |


## Runtime

There are 2 different backend editions for OSFUI, recommended Webview2, and CEF which bundles the runtime.

Both editions require SFSE, Address Library, and OSF Settings 1.2.0 or a compatible newer release.

| Edition | Recommendation | Browser requirement |
| --- | --- | --- |
| **WebView2 - recommended default** | Choose this for most installations: smaller download and lower measured browser CPU and memory overhead. | Microsoft WebView2 Evergreen Runtime |
| **CEF - bundled-runtime alternative** | Choose this when you want the browser runtime included with OSF UI. It has a larger download and higher measured CPU and memory overhead. | Bundled Chromium |

## Optional World Screens extension

[OSF UI - World Screens](extensions/world-screens/README.md) adds material-backed
in-world displays in a separate DLL and package. It shares this repository and uses
core's browser and input services. The extension is an unpublished development build;
it requires the matching core source revision. Ordinary core installs do not include it.
Release builds of core also leave out the world views it needs (manifest `kind: "world"`
and the `OSFUI_RequestSurfaces` export); build core with `xmake f --world_views=y` to use it.

## Build and test

Use XMake, an MSVC compiler with C++23 support. 

```powershell
git submodule update --init --recursive
pwsh tools/setup.ps1
xmake f -P . -m releasedbg --browser_backend=webview2
xmake build
```

Deploy and package builds also compile `OSFUI.psc`; set `PAPYRUS_COMPILER` and `PAPYRUS_IMPORTS` if the Creation Kit compiler is outside the defaults in `tools/build-papyrus.ps1`.

Run the desktop native tests with `xmake test` (no game needed). It builds and runs every
suite in `tests/native` and `extensions/world-screens/tests`, including the runtime lifecycle
scenarios against both editions; `xmake test <target>/<scenario>` runs one. The suites are
listed in one table near the end of `xmake.lua`. Web-side tests run with
`node --test tests/native/*.cjs extensions/world-screens/tests/*.mjs`.

### Release packages

`pwsh tools/package.ps1` builds, validates, and zips each edition into `dist/` (or `-OutDir`) as
`OSF-UI-v<version>-<tag>-<edition>.zip` with `.sha256` and `.manifest.json` beside it; it never deploys or publishes.
`-Backend webview2|cef` packages one edition (default `both`); `-Tag` defaults to `rc` (pass `-Tag ''` for none);
`-Version` must match `src/Core/Version.h`. `-SkipBuild` reuses `build/package/native/<edition>`, and `-RequireClean`
refuses a dirty tree for release builds. PDBs are left out unless `-IncludePdb` (`-NoPdb` is accepted for old commands).
`pwsh tools/package-world-screens.ps1 [-OutDir <dir>] [-IncludePdb]` builds the optional extension with the current
`xmake f` configuration and zips it into `dist/` the same way.

## License

[GPL-3.0](LICENSE) with the additional permissions in [EXCEPTIONS](EXCEPTIONS).
