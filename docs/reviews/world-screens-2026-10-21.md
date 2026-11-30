# World Screens review, October 21, 2026

These six fixes were in place at `4465462d`. Native regression tests covered screen bindings, navigation state and surface lifecycle for WebView2 and CEF.

| Finding | Fix | Commit |
| --- | --- | --- |
| Input stayed active after the selected screen reported loss of material or geometry readiness. | End the forwarded interaction when its binding becomes unready, even if another mirror keeps the feed alive. Preserve the information needed to restore the material. | `532fcab4` |
| Stopping a WebView2 navigation could leave the toolbar and audio waiting for load completion. | Settle cancellation for the current navigation, preserve any usable document and ignore stale callbacks. | `f7d4de73` |
| CEF could report success after a navigation error. | Keep the failed state through the following load-end callback, until a new document commits. | `e9f9647b` |
| The binding tests failed to compile, and XMake omitted surface lifecycle cases. | Move engine audio sampling into `ScreenAudio` and register the browser, consent and reload tests for both editions. | `532fcab4`, `e9f9647b`, `dc41b140` |
| Developer reload skipped instantiated world views. | Refresh each surface through its owning host and cancel requests and input associated with the old document. | `dc41b140` |
| Browser TV counted one feed lease for several bound TVs. | Publish the logical bound-reference count through Surfaces ABI 1.3 and aggregate feed demand once per update. | `1a1f98c9`, `04d3bef8` |

Subsequent Starfield runs covered multiple TVs, stop and navigation failure, save/load, cell unload and host recovery on both editions. The game validation records the tested revisions and recovery timings. A separate idle comparison isolates the effect of changes to the browser page. [Game validation](world-screens-game-validation-2026-10-21.md) · [Idle CPU and memory measurements](world-screens-idle-review-2026-10-21.md)

## Deferred on November 30, 2026

A native probe removed the selected reference and its 3D while another mirror kept the feed alive. The selected binding still reported its cached ready state, so the October cancellation check had no readiness change to act on. Browser TV, Starcade and SSSE release their bindings on unload and cell detach. Revisit this if a supported consumer retains exclusive input after its selected reference disappears. If reproduced, check only the selected reference during existing game-thread interaction processing. [Binding readiness](../../extensions/world-screens/src/World/ScreenBindings.cpp) · [Interaction update](../../extensions/world-screens/src/Extension.cpp) · [Browser TV unload handling](../../extensions/browser-tv/data/Scripts/Source/OSFBrowserTV.psc)
