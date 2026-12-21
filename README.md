# OSF UI

A web view framework for Starfield.

OSF UI **2.1.1** supports 2 different backends, WebView2 and CEF. See [Runtime](#runtime) for edition requirements.

**Making a mod with OSF UI? Start with the [authoring guide](docs/authoring.md).**

| Reference | Use it to |
| --- | --- |
| [osfui.d.ts](sdk/osfui.d.ts) | Call `send`, `request`, `on`, and `state` from a page |
| [OSFUI.h](sdk/OSFUI.h) | Open views, handle messages, and publish state from C++ (`OSFUI::API::Client` via `OSFUI_RequestAPI`) |
| [OSFUI.psc](data/Scripts/Source/OSFUI.psc) | The same from Papyrus |
| [manifest.schema.json](docs/schema/manifest.schema.json) | Describe a view |
| [Settings example](examples/settings-view/README.md) | Open a view from an OSF Settings hotkey and forward a setting |

## Runtime

There are 2 different backend editions for OSFUI: Webview2 (recommended), and CEF.

Install the plugin, browser host and shared web helper together. Browser protocol 13 waits for each surviving page to acknowledge a game load before accepting commands for the new save.

Both editions require SFSE, Address Library, and OSF Settings 1.3.1 or a compatible newer release.

| Edition | Recommendation | Browser requirement |
| --- | --- | --- |
| **WebView2 - recommended default** | Choose this for most installations: smaller download and lower measured browser CPU and memory overhead. | [Microsoft WebView2 Evergreen Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703) |
| **CEF** | Choose this when you want the browser runtime included with OSF UI. It has a larger download and higher measured CPU and memory overhead. | None (bundled) |

Both editions wait for a usable D3D12 frame before enabling pointer input. If the
game cannot import the browser's frame buffers, OSF UI closes the overlay, releases
input and pause, and retries the browser host with shared memory.

If a D3D12 completion signal fails, OSF UI makes up to three attempts on the
same queue. If all three fail, it disables the overlay for the session and
releases input and pause. GPU resources stay reserved until completion is
proven. If a fullscreen surface cannot allocate its descriptors or
textures, OSF UI ends that interaction. The HUD and the in-world surface
remain available.

Individual views retry failed loads after 2, 5, then 15 seconds. Repeated wake
failures leave the scheduled retry time unchanged. A successful load resets the
view's retry budget.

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

Before a release, run the [dependent mod harness](tests/consumers/README.md) against the current
Nexus mods that require OSF UI.

Run `pwsh tools/profiling/Test-Performance.ps1` to check the native hot paths, World Screens
bindings and view cache against the [performance budgets](tools/profiling/README.md).
Add `-Desktop` to measure both built browser hosts with a real GPU consumer.

## License

[GPL-3.0](LICENSE) with the additional permissions in [EXCEPTIONS](EXCEPTIONS).
