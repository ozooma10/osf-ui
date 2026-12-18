import("core.project.config")
import("core.project.project")

-- Stages a complete standalone Skyrim mod archive layout under dist/osk-ui/<backend>/
-- without modifying any live game or mod manager folder.
function stage(target, required)
    local projectdir = os.projectdir()
    local backend = config.get("browser_backend") or "webview2"
    assert(backend == "webview2" or backend == "cef", "Unknown browser backend: " .. tostring(backend))

    local outdir = path.join(projectdir, "dist", "osk-ui", backend)
    local pluginsdir = path.join(outdir, "SKSE", "Plugins")
    local uidata = path.join(pluginsdir, "OSK", "UI")
    local shareddir = path.join(uidata, "views", "shared")
    local bindir = path.join(uidata, "bin")
    local scriptsdir = path.join(outdir, "Scripts", "Source")

    os.mkdir(pluginsdir)
    os.mkdir(shareddir)
    os.mkdir(bindir)
    os.mkdir(scriptsdir)

    -- Plugin binary + PDB + default INI
    os.cp(target:targetfile(), path.join(pluginsdir, path.filename(target:targetfile())))
    if os.isfile(target:symbolfile()) then
        os.cp(target:symbolfile(), path.join(pluginsdir, path.filename(target:symbolfile())))
    end
    local prisma = project.target("PrismaUI")
    if prisma and os.isfile(prisma:targetfile()) then
        os.cp(prisma:targetfile(), path.join(pluginsdir, path.filename(prisma:targetfile())))
        if os.isfile(prisma:symbolfile()) then
            os.cp(prisma:symbolfile(), path.join(pluginsdir, path.filename(prisma:symbolfile())))
        end
    elseif required then
        raise("OSK UI PrismaUI drop-in shim was not built")
    end
    os.cp(path.join(projectdir, "data", "Skyrim", "SKSE", "Plugins", "OSKUI.ini"),
        path.join(pluginsdir, "OSKUI.ini"))

    -- Shared web kit (ship both oskui.js and osfui.js pointing at the unified helper)
    os.cp(path.join(projectdir, "web", "osfui.js"), path.join(shareddir, "osfui.js"))
    os.cp(path.join(projectdir, "web", "osfui.js"), path.join(shareddir, "oskui.js"))
    os.cp(path.join(projectdir, "web", "osfui.css"), path.join(shareddir, "osfui.css"))
    os.cp(path.join(projectdir, "web", "gamepadnav.js"), path.join(shareddir, "gamepadnav.js"))

    os.execv("pwsh", {"-NoProfile", "-File", path.join(projectdir, "tools", "build-skyrim-papyrus.ps1"),
        "-Destination", path.join(outdir, "Scripts", "OSKUI.pex")})
    os.cp(path.join(projectdir, "data", "Skyrim", "Scripts", "Source", "OSKUI.psc"),
        path.join(scriptsdir, "OSKUI.psc"))

    -- Out-of-process browser broker + selected browser host
    local broker = project.target("osfui-browser-broker")
    if not broker or not os.isfile(broker:targetfile()) then
        if required then raise("OSK UI browser broker was not built") end
        return
    end
    os.mkdir(path.join(bindir, "broker"))
    os.cp(broker:targetfile(), path.join(bindir, "broker", "osfui_browser_broker.exe"))

    if backend == "cef" then
        local runtime = path.join(projectdir, "build", "cef-host", "runtime")
        for _, name in ipairs({"osfui_cef_host.exe", "osfui_cef_host.dll", "libcef.dll", "cef.lock.json", "runtime-manifest.json"}) do
            if not os.isfile(path.join(runtime, name)) then
                if required then raise("CEF runtime is incomplete: " .. name) end
                return
            end
        end
        os.mkdir(path.join(bindir, "cef"))
        os.cp(path.join(runtime, "*"), path.join(bindir, "cef"))
    else
        local host = project.target("osfui-webview2-host")
        if not host or not os.isfile(host:targetfile()) then
            if required then raise("OSK UI WebView2 host was not built") end
            return
        end
        os.cp(host:targetfile(), path.join(bindir, "osfui_webview2_host.exe"))
    end

    cprint("${dim}staged OSK UI (%s) to %s", backend, outdir)
end
