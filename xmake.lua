set_project("OSF UI")
set_version("2.1.1")
set_license("GPL-3.0")
set_languages("c++23")
set_warnings("allextra")
set_encodings("utf-8")

add_rules("mode.debug", "mode.releasedbg")
add_rules("plugin.vsxmake.autoupdate")

option("game")
    set_default("starfield")
    set_values("starfield", "skyrim")
    set_showmenu(true)
    set_description("Target game runtime: starfield (OSF UI) or skyrim (OSK UI)")
option_end()

if is_config("game", "skyrim") then
    includes("lib/commonlibsse-ng")
else
    includes("lib/commonlibsf")
end

add_requires("nlohmann_json 3.11.3")

option("browser_backend")
    set_default("webview2")
    set_values("webview2", "cef")
    set_showmenu(true)
    set_description("Browser edition: webview2 (recommended default), cef (bundled-runtime alternative)")
option_end()

-- Unreleased: world views (manifest kind "world") and the OSFUI_RequestSurfaces export that
-- World Screens needs. Off in release packages until the extension is published.
option("world_views")
    set_default(false)
    set_showmenu(true)
    set_description("Build world views and the Surfaces export for the unpublished World Screens extension")
option_end()

option("profile_trace")
    set_default(false)
    set_showmenu(true)
    set_description("Compile diagnostic bridge/WGC tracing hooks into the WebView2 browser host")
    add_defines("OSFUI_PROFILE_TRACE=1")
option_end()

option("test_asan")
    set_default(false)
    set_showmenu(true)
    set_description("Build desktop unit tests and CommonLibSF with MSVC AddressSanitizer (disables mod deploy)")
option_end()

if has_config("test_asan") then
    set_policy("build.sanitizer.address", true)
    add_cxxflags("/bigobj")
    add_ldflags("/INCREMENTAL:NO", { force = true })
end

target("osfui-cef-host")
    set_kind("phony")
    set_default(false)
    add_packages("nlohmann_json")
    on_build(function(target)
        local json = target:pkg("nlohmann_json")
        os.execv("pwsh", {"-NoProfile", "-File", path.join(os.projectdir(), "tools", "build-cef-host.ps1"),
            "-JsonInclude", path.join(json:installdir(), "include")})
    end)

-- The mirrored host is self-contained: static CRT and WebView2 loader.
target("osfui-browser-broker")
    set_kind("binary")
    set_basename("osfui_browser_broker")
    set_default(false)
    set_runtimes("MT")
    add_files("tools/browser_broker/main.cpp", "tools/browser_shared/BrowserBrokerLaunch.cpp")
    add_includedirs("tools/browser_shared")
    add_syslinks("user32", "shell32", "ole32", "oleaut32", "uuid", "advapi32", "taskschd", "comsuppw")
    add_ldflags("/SUBSYSTEM:WINDOWS", {force=true})

target("osfui-webview2-host")
    set_kind("binary")
    set_basename("osfui_webview2_host")
    set_default(false)
    set_runtimes("MT")
    add_rules("utils.bin2c")
    add_files("tools/webview2_host/**.cpp", "tools/browser_shared/BrowserPipe.cpp", "tools/browser_shared/BrowserTextureRing.cpp")
    add_files("tools/webview2_host/scripts/**.js", { rule = "utils.bin2c" })
    add_files("tools/browser_shared/bridge-core.js", "tools/browser_shared/network-guard.js",
        "tools/browser_shared/performance-overlay.js", "tools/browser_shared/mouse-input.js",
        "tools/browser_shared/prisma-compat.js", { rule = "utils.bin2c" })
    add_files("src/Compat/V1/web-transport.js", { rule = "utils.bin2c" })
    add_headerfiles("tools/webview2_host/**.h", "tools/browser_shared/**.h")
    add_includedirs("src", "tools/browser_shared")
    add_packages("nlohmann_json")
    add_options("profile_trace")
    add_syslinks(
        "d3d11", "dxgi", "windowsapp", "runtimeobject", "CoreMessaging", "winmm",
        "ole32", "oleaut32", "uuid", "advapi32", "user32", "shell32", "taskschd", "comsuppw")
    add_ldflags("/SUBSYSTEM:WINDOWS", { force = true })
    on_load(function(target)
        local sdk = os.getenv("WEBVIEW2_SDK_DIR")
        if not sdk or sdk == "" then
            sdk = path.join(os.projectdir(), "external", "webview2")
        end
        local native = path.join(sdk, "build", "native")
        if not os.isfile(path.join(native, "include", "WebView2.h")) then
            raise("OSFUI WebView2 host: unpack Microsoft.Web.WebView2 into " ..
                "external/webview2 or set WEBVIEW2_SDK_DIR to the NuGet package root")
        end
        target:add("includedirs", path.join(native, "include"))
        target:add("linkdirs", path.join(native, "x64"))
        target:add("links", "WebView2LoaderStatic")
    end)

target("wv2-cdp-smoke")
    set_kind("binary")
    set_default(false)
    set_runtimes("MT")
    add_files("tests/native/wv2_cdp_smoke.cpp")
    add_includedirs("src", "tools/browser_shared")
    add_packages("nlohmann_json")
    add_syslinks("ole32", "user32", "version", "shlwapi", "advapi32")
    on_load(function(target)
        local sdk = os.getenv("WEBVIEW2_SDK_DIR") or path.join(os.projectdir(), "external", "webview2")
        target:add("includedirs", path.join(sdk, "build", "native", "include"))
        target:add("linkdirs", path.join(sdk, "build", "native", "x64"))
        target:add("links", "WebView2LoaderStatic")
    end)

rule("osfui.overlay-shader")
    set_extensions(".hlsl")
    on_load(function(target)
        target:add("includedirs", path.join(target:autogendir(), "shaders"))
    end)
    on_preparecmd_file(function(target, batchcmds, sourcefile, opt)
        import("lib.detect.find_tool")
        local vcvars = target:toolchain("msvc"):config("vcvars")
        local fxc = vcvars and vcvars.WindowsSdkDir and vcvars.WindowsSDKVersion and
            path.join(vcvars.WindowsSdkDir, "bin", vcvars.WindowsSDKVersion, "x64", "fxc.exe") or nil
        if not fxc or not os.isfile(fxc) then
            local tool = find_tool("fxc")
            fxc = tool and tool.program or nil
        end
        assert(fxc and os.isfile(fxc), "fxc.exe not found in Windows SDK or PATH")
        local name = path.basename(sourcefile)
        local profile = assert(({OverlayVS = "vs_5_0", OverlayPS = "ps_5_0"})[name],
            "unknown overlay shader profile for " .. sourcefile)
        local outdir = path.join(target:autogendir(), "shaders")
        local header = path.join(outdir, name .. ".h")
        batchcmds:mkdir(outdir)
        batchcmds:show_progress(opt.progress, "compiling shader %s", sourcefile)
        batchcmds:vrunv(fxc, {"/nologo", "/O3", "/T", profile, "/E", "main", "/Fh", header, "/Vn", name, sourcefile})
        batchcmds:add_depfiles(sourcefile)
        batchcmds:set_depmtime(os.mtime(header))
        batchcmds:set_depcache(target:dependfile(header))
    end)
rule_end()

if is_config("game", "skyrim") then
    -- Drop-in Prisma UI 1.5.1 API shim forwarding to OSKUI.dll.
    target("PrismaUI")
        set_basename("PrismaUI")
        set_version("1.5.1")
        set_default(false)
        set_values("commonlib.plugin.install", false)
        add_rules("commonlibsse-ng.plugin", {
            name = "PrismaUI",
            author = "ozooma10 (OSK UI Drop-In)",
            description = "Prisma UI 1.5.1 drop-in compatibility shim for OSK UI",
            email = "ozooma10@users.noreply.github.com"
        })
        add_files("src/Skyrim/PrismaShim/main.cpp")
        after_config(function(target)
            import("core.project.config")
            local backend = config.get("browser_backend") or "webview2"
            target:set("installdir", path.join(os.projectdir(), "dist", "osk-ui", backend))
        end)
        before_build(function(target)
            target:set("installfiles", nil)
        end)
        on_install(function() end)
    target_end()

    -- Skyrim SE/AE/GOG port (OSK UI). Stages into dist/osk-ui/<backend>/ only.
    target("OSK UI")
        set_basename("OSKUI")
        set_version("2.1.2")
        set_values("commonlib.plugin.install", false)
        add_defines("OSFUI_GAME_SKYRIM=1")
        add_defines("OSFUI_BROWSER_CEF=" .. (get_config("browser_backend") == "cef" and "1" or "0"))
        add_defines("OSFUI_WORLD_VIEWS=0")
        add_rules("commonlibsse-ng.plugin", {
            name = "OSK UI",
            author = "ozooma10",
            description = "Web Interface Framework for Skyrim (" .. (get_config("browser_backend") or "webview2") .. ")",
            email = "ozooma10@users.noreply.github.com"
        })

        add_packages("nlohmann_json")

        add_syslinks(
            "d3d11", "dxgi", "shell32", "ole32", "xinput", "user32", "imm32",
            -- out-of-process host client (pipe ACL + Explorer/TaskScheduler broker)
            "oleaut32", "uuid", "comsuppw", "taskschd", "advapi32")

        add_files("src/**.cpp")
        remove_files(
            "src/main.cpp",
            "src/Core/Plugin.cpp",
            "src/Core/Paths.cpp",
            "src/API/PapyrusApi.cpp",
            "src/API/PapyrusBindHook.cpp",
            "src/Compat/V1/**.cpp",
            "src/Composite/D3D12Compositor.cpp",
            "src/Composite/D3D12Operations.cpp",
            "src/Composite/D3D12SharedRing.cpp",
            "src/Composite/EngineD3D12.cpp",
            "src/Composite/UiPass.cpp",
            "src/Dependency/OSFSettingsClient.cpp",
            "src/Input/ControlLayer.cpp",
            "src/Input/FocusMenu.cpp",
            "src/Input/FreeCursor.cpp",
            "src/Input/MenuEventSink.cpp",
            "src/Input/SimPause.cpp",
            "src/Skyrim/PrismaShim/**.cpp",
            "src/Surfaces/**.cpp")
        add_rules("osfui.overlay-shader")
        add_files("src/Composite/*.hlsl")
        add_headerfiles("src/**.h", "sdk/**.h")
        add_includedirs("src", "tools/browser_shared", "sdk")
        set_pcxxheader("src/pch.h")

        after_config(function(target)
            import("core.project.config")
            local backend = config.get("browser_backend") or "webview2"
            target:set("installdir", path.join(os.projectdir(), "dist", "osk-ui", backend))
        end)
        before_build(function(target)
            target:set("installfiles", nil)
        end)
        on_install(function() end)
        after_build(function(target)
            if has_config("test_asan") then return end
            import("skyrim_payload", { rootdir = path.join(os.projectdir(), "tools", "xmake") })
            skyrim_payload.stage(target, false)
        end)
        after_install(function(target)
            import("skyrim_payload", { rootdir = path.join(os.projectdir(), "tools", "xmake") })
            skyrim_payload.stage(target, true)
        end)

        add_deps("osfui-browser-broker", "PrismaUI")
        if get_config("browser_backend") == "cef" then
            add_deps("osfui-cef-host")
        else
            add_deps("osfui-webview2-host")
        end
    target_end()
else
-- target name == repo folder == MO2 mod folder (deploy goes to XSE_SF_MODS_PATH\<target name>)
target("OSF UI")
    -- Keep the binary basename independent of the MO2 folder name.
    set_basename("OSFUI")
    if has_config("test_asan") then
        set_values("commonlib.plugin.install", false)
    end
    add_defines("OSFUI_GAME_STARFIELD=1")
    add_defines("OSFUI_BROWSER_CEF=" .. (get_config("browser_backend") == "cef" and "1" or "0"))
    add_defines("OSFUI_WORLD_VIEWS=" .. (get_config("world_views") and "1" or "0"))
    add_rules("commonlibsf.plugin", {
        name = "OSF UI",
        author = "ozooma10",
        description = "Web Interface Framework for Starfield (" .. (get_config("browser_backend") or "webview2") .. ")",
        email = "ozooma10@users.noreply.github.com"
    })

    add_packages("nlohmann_json")

    add_syslinks(
        "d3d12", "shell32", "ole32", "xinput", "user32", "imm32",
        -- out-of-process host client (pipe ACL + Explorer/TaskScheduler broker)
        "oleaut32", "uuid", "comsuppw", "taskschd", "advapi32")

    add_files("src/**.cpp")
    remove_files("src/Skyrim/**.cpp")
    add_rules("osfui.overlay-shader")
    add_files("src/Composite/*.hlsl")
    add_headerfiles("src/**.h", "sdk/**.h")
    add_includedirs("src", "tools/browser_shared", "sdk")
    set_pcxxheader("src/pch.h")

    before_build(function(target)
        if os.getenv("XSE_SF_MODS_PATH") or os.getenv("XSE_SF_GAME_PATH") then
            import("runtime_payload", { rootdir = path.join(os.projectdir(), "tools", "xmake") })
            runtime_payload.build_papyrus()
        end
    end)
    -- Redeploy data even when the DLL itself did not change.
    after_build(function(target)
        if has_config("test_asan") then return end
        import("runtime_payload", { rootdir = path.join(os.projectdir(), "tools", "xmake") })
        runtime_payload.deploy(target)
    end)

    -- `xmake install` skips before_build, so packaging needs this install hook.
    before_install(function(target)
        import("runtime_payload", { rootdir = path.join(os.projectdir(), "tools", "xmake") })
        runtime_payload.build_papyrus()
    end)
    after_install(function(target)
        import("runtime_payload", { rootdir = path.join(os.projectdir(), "tools", "xmake") })
        runtime_payload.install(target)
    end)

    -- The host must exist before data deployment packages it.
    add_deps("osfui-browser-broker")
    if get_config("browser_backend") == "cef" then
        add_deps("osfui-cef-host")
    else
        add_deps("osfui-webview2-host")
    end

-- Optional extension; the ordinary core build and package do not install it.
target("OSF UI - World Screens")
    set_default(false)
    set_basename("OSFUIWorldScreens")
    if has_config("test_asan") then
        set_values("commonlib.plugin.install", false)
    end
    set_version("0.1.0")
    add_rules("commonlibsf.plugin", {name="OSF UI - World Screens", author="ozooma10", description="Optional material-backed world displays for OSF UI"})
    add_files("extensions/world-screens/src/**.cpp", "src/Composite/EngineD3D12.cpp", "src/Core/Json.cpp", "src/Core/Log.cpp")
    add_includedirs("extensions/world-screens/src", "src", "sdk", "tools/browser_shared")
    add_packages("nlohmann_json")
    add_syslinks("d3d12", "bcrypt", "ole32", "user32", "version")
    set_pcxxheader("src/pch.h")
    -- Papyrus + data: on every install, and on builds only when a deploy path is set.
    after_build(function(target)
        if has_config("test_asan") then return end
        import("world_screens_payload", {rootdir=path.join(os.projectdir(),"tools","xmake")}).stage(target, false)
    end)
    after_install(function(target)
        import("world_screens_payload", {rootdir=path.join(os.projectdir(),"tools","xmake")}).stage(target, true)
    end)
end

-- Native unit tests: `xmake test` builds and runs every suite (desktop only, no game).
-- Defaults match the old tests/native runner: stubs/pch.h force-included, asserts on.
local function join(...)
    local out = {}
    for _, list in ipairs({...}) do for _, item in ipairs(list) do table.insert(out, item) end end
    return out
end

local function native_test(name, files, opts)
    opts = opts or {}
    target(name)
        set_kind("binary")
        set_default(false)
        -- mode.releasedbg sets NDEBUG after target undefines on the command line.
        add_forceincludes(path.join(os.projectdir(), "tests/native/stubs/test_assertions.h"))
        add_files(table.unpack(files))
        if opts.includes then add_includedirs(table.unpack(opts.includes)) end
        if not opts.isolated then
            add_includedirs("tests/native/stubs", "tests/native", "src", "sdk", "tools/browser_shared")
            set_pcxxheader("tests/native/stubs/pch.h")
            add_packages("nlohmann_json")
        end
        if opts.defines then add_defines(table.unpack(opts.defines)) end
        if opts.syslinks then add_syslinks(table.unpack(opts.syslinks)) end
        if opts.rundir then set_rundir(os.projectdir()) end
        for _, scenario in ipairs(opts.scenarios or {"default"}) do
            if scenario == "default" then add_tests("default") else add_tests(scenario, {runargs = join({scenario}, opts.args or {})}) end
        end
    target_end()
end

local bridge = {"src/API/BridgeApi.cpp", "src/Views/ViewRequestQueue.cpp", "src/Bridge/MessageBridge.cpp", "src/Core/Json.cpp"}
local legacy = {"src/Compat/V1/LegacyBridge.cpp", "src/Compat/V1/SettingsCodec.cpp", "src/Compat/V1/KeyNames.cpp"}
local manifest = {"src/Views/ViewManifest.cpp", "src/Views/ViewManager.cpp", "src/Core/Json.cpp"}

-- {suite, extra sources, options}; the test source is tests/native/<suite>_tests.cpp.
for _, suite in ipairs({
    {"absolute_mouse_mapping"},
    {"adaptive_view_geometry"},
    {"api_version", join({"src/API/Exports.cpp"}, bridge)},
    {"bridge_api", bridge},
    {"browser_backend"},
    {"browser_host_recovery"},
    {"browser_host_retirement"},
    {"browser_storage", {"src/Render/BrowserHostRuntime.cpp", "src/Views/ViewCache.cpp"}},
    {"cef_assets"},
    {"cef_composition"},
    {"cef_navigation"},
    {"cef_paint_damage"},
    {"compat_v1", join({"src/Compat/V1/SettingsCodec.cpp", "src/Compat/V1/KeyNames.cpp", "src/Compat/V1/LegacyViews.cpp"}, manifest), {rundir = true}},
    -- Installed consumer mods; skips unless tests/consumers/Test-Consumers.ps1 sets OSFUI_CONSUMER_DATA.
    {"consumer_mods", join({"src/Compat/V1/SettingsCodec.cpp", "src/Compat/V1/KeyNames.cpp", "src/Compat/V1/LegacyViews.cpp",
        "tools/browser_shared/BrowserPipe.cpp"}, manifest), {rundir = true, syslinks = {"advapi32"}}},
    {"dev_view_files", {"src/Views/Dev/DevViewFiles.cpp", "src/Views/Dev/DevViewReloadWorker.cpp", "src/Views/ViewCache.cpp"}},
    {"gamepad_navigation"},
    {"gamepad_session", {"src/Input/GamepadSession.cpp", "src/Input/ViewInputGrants.cpp"}},
    {"hardware_cursor", {"src/Input/HardwareCursor.cpp"}, {includes = {"tests/native/cursor_stubs"}}},
    {"json", {"src/Core/Json.cpp"}},
    {"legacy_bridge", join(legacy, bridge), {rundir = true}},
    {"legacy_papyrus", join({"src/Compat/V1/PapyrusAdapter.cpp", "src/API/PapyrusApi.cpp"}, legacy, bridge), {rundir = true}},
    {"local_view_uri"},
    {"papyrus_call"},
    {"papyrus_form", join({"src/Compat/V1/PapyrusAdapter.cpp", "src/Compat/V1/KeyNames.cpp", "src/API/PapyrusApi.cpp", "src/Bridge/RetainedStateStore.cpp"}, bridge)},
    {"raw_input_packet"},
    {"settings_client", join({"src/Dependency/OSFSettingsClient.cpp"}, bridge), {rundir = true}},
    {"settings_view_example", join({"examples/settings-view/src/SettingsViewConsumer.cpp"}, bridge)},
    {"shared_frame_state"},
    {"surface_frames", {"src/Surfaces/SurfaceFrames.cpp", "src/Composite/D3D12Operations.cpp", "src/Render/SharedFrameConsumer.cpp",
        "tools/browser_shared/BrowserTextureRing.cpp", "src/Core/Json.cpp"},
        {includes = {"src"}, syslinks = {"d3d11", "d3d12", "dxgi"}}},
    {"texture_ring_slots"},
    {"view_cache", {"src/Views/ViewCache.cpp"}},
    {"view_manifest", manifest, {defines = {"OSFUI_WORLD_VIEWS=1"}}},
    {"view_manifest", manifest, {defines = {"OSFUI_WORLD_VIEWS=0"}, variant = "release"}},
    {"view_open_coordinator", {"src/Views/ViewOpenCoordinator.cpp"}},
    {"view_presentation_controller", {"src/Views/ViewPresentationController.cpp"}},
    {"view_request_queue", {"src/Views/ViewRequestQueue.cpp"}},
    {"view_reveal_gate", {"src/Views/ViewRevealGate.cpp"}},
    {"wndproc_chain"},
    {"wv2_bounded_queue"},
    {"wv2_capture_timing", {}, {includes = {"tools/webview2_host"}, syslinks = {"winmm"}}},
    {"wv2_cdp_input", {"src/Core/Json.cpp"}},
    {"wv2_document_navigation", {"src/Views/ViewRecoveryTracker.cpp"}},
    {"wv2_messages", {"src/Core/Json.cpp"}},
    {"wv2_pipe", {"tools/browser_shared/BrowserPipe.cpp", "src/Core/Json.cpp"}, {syslinks = {"advapi32"}}},
    {"wv2_lifecycle", {"tools/browser_shared/BrowserPipe.cpp", "src/Core/Json.cpp"}, {syslinks = {"advapi32"}}},
}) do
    local variant = suite[3] and suite[3].variant
    native_test("osfui-" .. suite[1]:gsub("_", "-") .. (variant and ("-" .. variant) or "") .. "-tests",
        join({"tests/native/" .. suite[1] .. "_tests.cpp"}, suite[2] or {}), suite[3])
end

-- Exercise the production D3D12 pipeline on WARP with working and invalid shaders.
for _, invalid in ipairs({false, true}) do
    local name = invalid and "osfui-d3d12-pipeline-failure-tests" or "osfui-d3d12-shared-ring-tests"
    native_test(name, {
        "tests/native/d3d12_shared_ring_tests.cpp", "src/Surfaces/SurfaceFrames.cpp",
        "src/Composite/D3D12Compositor.cpp", "src/Composite/D3D12SharedRing.cpp",
        "src/Render/SharedFrameConsumer.cpp", "src/Views/ViewRevealGate.cpp",
    }, {includes = {"src"}, syslinks = {"d3d12", "dxgi"}})
    target(name)
        if invalid then
            add_includedirs("tests/native/invalid_shaders")
            add_defines("OSFUI_TEST_INVALID_SHADERS")
        else
            add_rules("osfui.overlay-shader")
            add_files("src/Composite/*.hlsl")
        end
    target_end()
end

target("osfui-wv2-lifecycle-tests")
    add_deps("osfui-webview2-host")
    set_rundir(os.projectdir())
    add_tests("session", {runargs = {"session"}})
target_end()

-- Real CommonLibSF ABI & atexit teardown regression tests (desktop only, stubbed REL::IDDB).

if not is_config("game", "skyrim") then
    for _, suite in ipairs({"focus_menu_abi", "hook_teardown"}) do
        target("osfui-" .. suite:gsub("_", "-") .. "-tests")
            set_kind("binary")
            set_default(false)
            add_deps("commonlibsf")
            add_packages("nlohmann_json")
            add_includedirs("src", "sdk", "tools/browser_shared")
            add_files("tests/native/" .. suite .. "_tests.cpp")
            add_forceincludes("SFSE/Impl/PCH.h")
            add_tests("default")
        target_end()
    end
end

-- The runtime lifecycle suite runs once per scenario, against both compiled editions.
for _, backend in ipairs({"webview2", "cef"}) do
    native_test(backend == "cef" and "osfui-runtime-lifecycle-cef-tests" or "osfui-runtime-lifecycle-tests", {
        "tests/native/runtime_lifecycle_tests.cpp", "tests/native/runtime_doubles.cpp", "tests/native/surface_frames_double.cpp",
        "src/Surfaces/SurfaceService.cpp", "src/Runtime/Runtime.cpp", "src/Runtime/RuntimeFrame.cpp", "src/Views/RuntimeViews.cpp",
        "src/Bridge/RuntimeBridge.cpp", "src/Input/RuntimeInput.cpp", "src/Input/InputCaptureController.cpp",
        "src/Input/PointerInputState.cpp", "src/Input/RelativePointerSession.cpp", "src/Input/GamepadSession.cpp",
        "src/Input/ViewInputGrants.cpp", "src/Views/ViewManifest.cpp", "src/Views/ViewManager.cpp",
        "src/Views/ViewPresentationController.cpp", "src/Views/ViewOpenCoordinator.cpp", "src/Views/ViewRevealGate.cpp",
        "src/Views/ViewRequestQueue.cpp", "src/Views/ViewLoadTracker.cpp", "src/Views/ViewRecoveryTracker.cpp",
        "src/API/BridgeApi.cpp", "src/Bridge/MessageBridge.cpp", "src/Bridge/RetainedStateStore.cpp",
        "src/Dependency/OSFSettingsClient.cpp", "src/Core/Json.cpp"}, {
        defines = {"OSFUI_BROWSER_CEF=" .. (backend == "cef" and "1" or "0"), "OSFUI_WORLD_VIEWS=1"}, args = {backend},
        scenarios = {"normal", "hud-menu-reopen", "pipeline-failure", "session-isolation", "load-during-drain", "menu-session",
            "reset-input", "reset-settlement", "retry-exhaustion", "developer-mode", "stale-selection", "missing-settings",
            "renderer-init-failure", "input-hook-failure", "focus-menu-failure", "menu-events-failure",
            "suppression-failure", "recovery", "game-device-failure", "surfaces", "surface-input", "surface-fullscreen",
            "surface-reload"}})
end

-- World Screens extension suites use their own engine stubs.
native_test("osfui-screen-binding-tests", {"extensions/world-screens/tests/screen_binding_tests.cpp"}, {
    isolated = true, includes = {"extensions/world-screens/tests/stubs", "extensions/world-screens/src"}})
native_test("osfui-screen-formid-tests", {"extensions/world-screens/tests/screen_formid_tests.cpp",
    "extensions/world-screens/src/World/ScreenFormId.cpp"}, {isolated = true, includes = {"extensions/world-screens/src"}})
native_test("osfui-surface-catalog-tests", {"extensions/world-screens/tests/surface_catalog_tests.cpp",
    "extensions/world-screens/src/World/SurfaceCatalog.cpp", "extensions/world-screens/src/World/WorldAssets.cpp"}, {
    isolated = true, includes = {"extensions/world-screens/src", "src"}, syslinks = {"bcrypt"}})

-- Skyrim (OSK UI) desktop unit & D3D11 WARP GPU compositor tests (run on both Starfield and Skyrim configs).
native_test("oskui-transport-config-tests", {
    "tests/native/skyrim_transport_config_tests.cpp",
    "src/Core/Json.cpp",
})

for _, failedFence in ipairs({false, true}) do
    target(failedFence and "oskui-d3d11-fence-tests" or "oskui-d3d11-overlay-tests")
        set_kind("binary")
        set_default(false)
        add_forceincludes(path.join(os.projectdir(), "tests/native/stubs/test_assertions.h"))
        add_files(
            failedFence and "tests/native/skyrim_d3d11_fence_tests.cpp" or "tests/native/skyrim_d3d11_overlay_tests.cpp",
            "src/Skyrim/Composite/D3D11OverlayRenderer.cpp",
            "src/Render/SharedFrameConsumer.cpp",
            "tools/browser_shared/BrowserTextureRing.cpp",
            "src/Core/Json.cpp")
        if not failedFence then
            add_files("src/Skyrim/Composite/DxvkVulkanImporter.cpp")
            add_syslinks("d3d12")
        end
        add_rules("osfui.overlay-shader")
        add_files("src/Composite/*.hlsl")
        add_includedirs("tests/native/stubs", "tests/native", "src", "sdk", "tools/browser_shared")
        set_pcxxheader("tests/native/stubs/pch.h")
        add_packages("nlohmann_json")
        add_syslinks("d3d11", "dxgi")
        add_tests("default")
    target_end()
end

native_test("oskui-prisma-compat-tests", {
    "tests/native/skyrim_prisma_compat_tests.cpp",
    "src/Views/ViewRecoveryTracker.cpp",
    "src/Skyrim/Prisma/PrismaCompatService.cpp",
    "src/Views/ViewPresentationController.cpp",
    "src/Core/Json.cpp",
}, {defines = {"OSFUI_GAME_SKYRIM=1"}})
