# World Screens browser surface

Selecting **Watch** on a Browser TV opens the page already playing on that TV.
Closing Watch returns control to the game and leaves the page playing on every
screen bound to `osfui.browser/tv`. All those screens share one browser host,
page and channel. [Browser TV](../../browser-tv/README.md)

## Bindings and lifetime

World Screens supplies the reserved `osfui.browser/tv` world view, its local
browser controls (the chrome), and the texture that content mods bind to their
screens. The manifest enables fullscreen and specifies a 1920 × 1080 surface
with a 64-pixel chrome band. Other world views can opt into fullscreen with
`"fullscreen": true`. Only the reserved view can declare a `browser` object.
[Shipped manifest](../data/SFSE/Plugins/OSF/UI/views/osfui.browser/tv/manifest.json)

World Screens acquires core's Surfaces ABI 1.3. This includes fullscreen
interaction (1.1), audio scenes (1.2) and the logical screen count (1.3).
Consumers use the extension's World Screens ABI 1.1 or the Papyrus API.
`BeginInteraction` requests in-world keyboard/controller interaction.
`BeginInteractionWith` selects the presentation explicitly. In Papyrus,
`OpenFullscreen(handle)` returning true means the request was queued. Admission
requires a ready binding and frame, two ticks of neutral input, and game focus
that allows the menu to open. [Core ABI](../../../sdk/OSFUI_Surfaces.h) ·
[Extension ABI](../../../sdk/OSFUI_WorldScreens.h) ·
[Papyrus API](../data/Scripts/Source/OSFUIWorldScreens.psc)

Binding handles last for one game session. Content mods save the view ID,
rebind after load or cell attachment, and release on unload or detachment.
Demand starts the host. After the last demand lease is released, core waits
for outstanding GPU reads and mirror refreshes before retiring it. The next
host can reopen the saved URL. Playback position belongs to the page.
[Browser TV binding script](../../browser-tv/data/Scripts/Source/OSFBrowserTV.psc)

## Presentation and input

The world textures and fullscreen compositor read the same fixed-size output.
Fullscreen pauses the game, shows a cursor, and letterboxes the surface to
the game window. The host lays out its existing views as follows.

| Presentation | Visible output |
| --- | --- |
| Playing in the world | The site fills the surface. |
| Playing in Watch | Chrome occupies the top band, with the site below. |
| Landing page, guide, or site error | Chrome fills the surface. Opening the guide keeps the site loaded. |

Core maps pointer coordinates through the letterbox. Clicks in the bars are
ignored, and a button release reaches the panel that received the press.
Keyboard focus follows the selected panel. Ctrl+L or F6 focuses the address
field. Escape or controller Back closes the guide first, then leaves a site's
own fullscreen mode if active, then exits Watch. Focus loss, loading and
opening an overlay can also end interaction. [Layout and pointer routing](../../../tools/browser_shared/BrowserSurface.h)

## Remote content

**Allow web browsing on World Screens** defaults off. Core reads
`osfuiworldscreens/allowWebBrowsing` at startup. Enabling or disabling it
takes effect after restarting Starfield. With consent off, demand opens only
the local chrome and its disabled message. Ordinary surfaces and overlays
keep their offline policy in either setting. [World Screens settings schema](../data/SFSE/Plugins/OSF/Settings/schemas/osfuiworldscreens.json)

With consent on, the host creates a separate top-level content view,
`osfui.browser/content`, for websites. Chrome alone receives the OSF bridge.
The host assigns these roles at creation. The remote page has no native
bridge or local asset mapping. Core also checks the requesting view before
accepting a browser command. [Content policy](../../../tools/browser_shared/BrowserContentPolicy.h) ·
[Browser requests](../../../src/Surfaces/SurfaceService.cpp)

Remote navigation accepts public HTTP and HTTPS addresses. The URL policy
rejects local names and private or reserved IP literals. Public popups that
pass validation navigate in the existing content view. Both hosts deny
downloads, external protocol launches and permission prompts. Address checks
operate on the URL. DNS rebinding and coverage of non-HTTP transports remain
limits of request interception. WebView2 file picker and print-preview
behavior also remain open acceptance items. [URL policy](../../../tools/browser_shared/BrowserRemoteUri.h) ·
[WebView2 host policy](../../../tools/webview2_host/RemoteContent.inl) ·
[CEF host policy](../../../tools/cef_host/Host.cpp)

## Chrome controls and storage

Chrome uses `osfui.request` for the following actions. [Chrome implementation](../data/SFSE/Plugins/OSF/UI/views/osfui.browser/tv/chrome.js)

| Request | Behavior |
| --- | --- |
| `browser.navigate` | Takes `input` and optional `searchEngine`. URL-like input must pass the URL policy. Search terms use DuckDuckGo, Google or Bing. DuckDuckGo is the default. |
| `browser.back`, `browser.forward`, `browser.reload`, `browser.stop` | Control the content view. |
| `browser.guide` | Takes a boolean `open`. The guide can be opened during Watch. |
| `browser.home` | With empty input, stops the channel and returns all its screens to the local guide. |
| `browser.mute`, `browser.close` | Set the channel's `muted` flag or end the active interaction. |
| `browser.clearData`, `browser.getState` | Clear browsing data or read the current browser state. |

The `browser.state` event reports the host-observed URL, title, navigation and
audio status alongside core's layout, error and bound-screen count. The count
includes logical bindings whose references are temporarily unloaded. Chrome
uses `audibleKnown` to decide whether to display a playing-audio indicator.

Each backend stores website cookies and sign-ins in its own browser profile
under the OSF UI local application data directory. Chrome stores its last URL,
pins, recent pages and search-engine choice in its own origin's local storage.
On startup it can navigate a blank, consent-enabled browser to the last URL.
Clear Data resets chrome's saved choices. WebView2 clears browsing data
through the profile API. CEF returns `restartRequired: true` and clears the
profile's Default and Content caches on the next host startup.
[WebView2 commands](../../../tools/webview2_host/BrowserSurface.inl) ·
[CEF commands](../../../tools/cef_host/BrowserSurface.inl)

<a id="production-cef-spatial-audio--2026-10-20"></a>
<a id="production-webview2-spatial-audio--2026-10-20"></a>

## Spatial audio

Both editions use the main world camera as listener. World Screens sends the
camera orientation, game master gain and up to 32 nearby loaded TV positions.
Each TV contributes a positional emitter for the shared stream. Gain is full
through one metre and fades to zero at 20 metres. Missing, expired or empty
scenes silence output. These rules apply during Watch as well as in the world.
[Scene sampling](../src/World/ScreenAudio.cpp) · [Audio contract](../../../sdk/OSFUI_SurfaceAudio.h)

- **CEF** captures PCM through its audio handler and mixes positional output
  with XAudio2 and X3DAudio. [CEF audio implementation](../../../tools/cef_host/SpatialAudio.cpp)
- **WebView2** keeps the source muted. Its embedded extension captures the
  source tab and sends it through Web Audio HRTF panners. The route depends
  on Chromium granting capture to the allowlisted extension ID. A capture
  failure leaves the source silent. [WebView2 audio implementation](../../../tools/webview2_host/SpatialAudio.cpp)

## Verification

The fullscreen fixture checks page identity, pointer mapping, pause and input
release. The game-validation report records world rendering and host recovery
for both editions. [Fullscreen fixture](../tests/manual/README.md) ·
[World Screens game validation](../../../docs/reviews/world-screens-game-validation-2026-10-21.md)

The audio records cover camera-relative playback, multiple TVs, Watch/close
continuity, save/load and retirement on cell detach. Physical-controller
coverage, endpoint changes, suspend/resume and audio/video synchronization
have separate acceptance requirements. [WebView2 validation](../../../tools/profiling/webview2-game-audio/VALIDATION.md) ·
[CEF production audio acceptance, October 20](https://github.com/ozooma10/osf-ui/blob/9d6d0c251a19b4f258823734936a27d6ab2a66a1/extensions/world-screens/docs/BROWSER_SURFACE.md#cef-production-audio-acceptance--2026-10-20)
