# OSK UI (Skyrim SE / AE / GOG Port)

OSK UI is the Skyrim target of this dual-game repository, sharing the out-of-process Chromium hosts (`webview2_host` and `cef_host`), shared frame ring transport, message bridge, view cache, live reload, and web SDK with OSF UI while adapting rendering, input, settings, and Papyrus to SKSE + CommonLibSSE-NG (SE 1.5.97, AE 1.6.x, and 1.7.99+/1.7.104).

## Build and Stage

Install [Caprica 0.3.0](https://github.com/Orvid/Caprica/releases/tag/v0.3.0) under `external/caprica/` or set `CAPRICA_EXE` to its executable. Staging compiles `OSKUI.psc` for Skyrim and verifies the PEX header and native names. Only the OSKUI script and its source ship. The `Form` declaration in `tools/skyrim/imports` is a compiler input.

Builds stage into `dist/osk-ui/<backend>/` and never touch live Skyrim `Data/` folders.

```powershell
# Recommended WebView2 edition (set COMMONLIB_PREBUILT=1 to use the SHA256-verified v9.3.0 static lib):
$env:COMMONLIB_PREBUILT = "1"
xmake f -P . -m releasedbg --game=skyrim --browser_backend=webview2
xmake build

# Bundled CEF edition:
xmake f -P . -m releasedbg --game=skyrim --browser_backend=cef
xmake build

# Switch back to Starfield (default):
xmake f -P . -m releasedbg --game=starfield --browser_backend=webview2
xmake build
```

## Staged Mod Layout

```text
dist/osk-ui/webview2/
  SKSE/Plugins/OSKUI.dll
  SKSE/Plugins/OSKUI.pdb
  SKSE/Plugins/OSKUI.ini
  SKSE/Plugins/PrismaUI.dll        (drop-in 1.5.1 shim -> OSKUI.dll)
  SKSE/Plugins/PrismaUI.pdb
  SKSE/Plugins/OSK/UI/
    bin/osfui_webview2_host.exe
    bin/broker/osfui_browser_broker.exe
    views/shared/{oskui.js,osfui.js,osfui.css,gamepadnav.js}
  Scripts/OSKUI.pex
  Scripts/Source/OSKUI.psc
```

## Prisma UI Drop-In Compatibility

`PrismaUI.dll` is a lightweight SKSE shim implementing StarkMP's Prisma UI `1.5.1` (`IVPrismaUI1` / `IVPrismaUI2` + `RequestPluginAPI`) C++ ABI and `window.prismaUi` JS runtime on top of `OSKUI.dll`.

- Existing compiled SKSE mods built for Prisma UI load HTML views from `Data/PrismaUI/views/` and execute out-of-process in Chromium over OSK UI's D3D11/DXVK shared texture ring (no Ultralight DLLs required).
- Toggle via `[Compat] PrismaCompat=true|false` in `Data/SKSE/Plugins/OSKUI.ini`.

Prisma views stay hidden until navigation succeeds. A failed view retries after 2, 5 and 15 seconds. Exhausting those attempts invalidates its handle and leaves other views running. The current view keeps focus and pause ownership until the replacement has loaded and OSK UI accepts the transfer. Focused Prisma pages receive gamepad button edges including LT and RT without synthetic navigation, Back or wheel events.

OSK UI reserves `oskui/prisma-<handle>` for internal views. A mod named `prisma` can register ordinary views such as `prisma/v1` with compatibility enabled or disabled. If a plugin callback throws a C++ exception, OSK UI logs the callback type and view ID and continues processing notifications.

## Rendering & DXVK / Vulkan Interop

Both browser hosts render off-process into a D3D11 shared texture ring + shared fence. OSK UI automatically chooses the best available transport tier:

1. **Native D3D11 zero-copy:** `ID3D11Device1::OpenSharedResource1` + `ID3D11Device5::OpenSharedFence` (`ID3D11DeviceContext4::Wait`).
2. **DXVK zero-copy Vulkan interop (Windows DXVK / Community Shaders DXVK):** Detects DXVK via `IDXGIVkInteropDevice`, imports the browser host's D3D11 NT texture handles into `VkImage` (`VK_KHR_external_memory_win32`) and shared fence into a Vulkan timeline semaphore (`VK_KHR_external_semaphore_win32`), and copies VRAM→VRAM directly into a DXVK-backed `ID3D11Texture2D` before compositing.
3. **SharedMemory fallback:** Automatically selected on Wine/Proton or if cross-API handle import fails, using the shared Win32 file-mapping frame ring (`preferSharedMemory=true` in `msg::Init`).

If GPU import fails after startup, the game requests a new shared-memory ring from the running host. The host republishes its latest frame and subsequent connections start in shared-memory mode. If OSK UI cannot map the replacement or create its D3D11 resources, it discards frames from that ring and requests host recovery. Keep the plugin and browser host from the same build. Browser protocol 13 requires the matching host and shared web helper for game-load isolation.

Override transport behavior in `Data/SKSE/Plugins/OSKUI.ini` (`Transport=auto|d3d11|dxvk|shared-memory`, `DxvkVulkanInterop=true|false`).

### Community Shaders, DX12, frame generation and HDR

Leave `Transport=auto`. Both browser editions detect `CommunityShaders.dll` at compositor startup. Enable HDR and frame generation in Community Shaders where your renderer supports them. OSK UI follows the same target as Skyrim's UI for both native and Prisma views.

On every visible game frame, OSK UI reads the current `kFRAMEBUFFER.RTV` before forwarding `Present`. [Community Shaders 2.1.5](https://github.com/community-shaders/skyrim-community-shaders/blob/v2.1.5/src/Features/HDRDisplay.cpp#L870-L923) can redirect that view alone to a separate RGBA8 layer. OSK UI blends premultiplied browser pixels there once. Community Shaders handles paper white, HDR encoding and UI composition for generated frames. The [D3D11On12 renderer](https://github.com/community-shaders/skyrim-community-shaders/blob/e81f9a50fe9a184957b62cfeb88b823a8076be92/src/D3D12Loader.cpp#L173-L196) also exposes a D3D11 view of its DX12 target.

OSK UI keeps no reference to the redirected view between frames. If the view is missing, belongs to another device or window, or has the wrong size or format, OSK UI uses its ordinary back buffer. Changing browser transport only affects how pixels reach Skyrim.

**Verification.** Run `xmake test "oskui-d3d11-overlay-tests/*"` on Windows for D3D11On12 pixel readback with a wrapped 10-bit scene and a separate UI layer. This test uses WARP and simulated target changes. For an in-game check, confirm `communityShaders=true` in the compositor startup log, then compare the same translucent HUD and menu with HDR and frame generation individually, together and off. Pan the camera, pause and resume, then resize. Check that text stays sharp, transparency and brightness match the other UI, and the overlay never disappears or draws twice.

## Authoring Views

Place view folders under `Data/SKSE/Plugins/OSK/UI/views/<mod-id>/<view-name>/` with the same `manifest.json` format documented in [authoring.md](authoring.md). Load `/shared/oskui.js` (or `/shared/osfui.js` — `window.oskui` and `window.osfui` alias the same bridge).

- **C++ SKSE plugins:** Include [sdk/OSKUI.h](../sdk/OSKUI.h) and call `OSKUI::API::Client::Init()` after SKSE `kPostPostLoad`.
- **Papyrus scripts:** Import `OSKUI.psc`; because Skyrim Papyrus lacks `Var[]`, callbacks receive JSON payload strings (`OnOSKUISend(string asName, string asPayloadJson, string asSourceViewId)` and `OnOSKUIRequest(..., string asReplyToken)`).
