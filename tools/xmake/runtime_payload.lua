import("core.base.json")
import("core.project.depend")
import("core.project.project")
import("core.project.config")

-- tools/xmake/payload_files.json maps installed path -> source; tests/package reads the same list.
function payload_files(name)
    return json.loadfile(path.join(os.projectdir(), "tools", "xmake", "payload_files.json"))[name]
end

-- `replaced` (relative to installdir) is cleared only after every source is known to exist.
function copy_payload(name, installdir, replaced)
    local files = payload_files(name)
    for _, source in pairs(files) do
        if not os.isfile(path.join(os.projectdir(), source)) then
            raise("OSF UI payload source is missing: " .. source)
        end
    end
    if replaced then os.rm(path.join(installdir, replaced)) end
    for destination, source in pairs(files) do
        -- Reassigning the loop key breaks next() on current xmake ("invalid key to 'next'").
        local installed = path.join(installdir, destination)
        os.mkdir(path.directory(installed))
        os.cp(path.join(os.projectdir(), source), installed)
    end
end

function build_papyrus()
    os.execv("pwsh", { "-NoProfile", "-File", path.join(os.projectdir(), "tools", "build-papyrus.ps1") })
end

local function sync_data(target)
    local installdir = target:installdir()
    -- views is shared with consumer mods in direct-to-game installs; replace only our web kit.
    -- Legacy OSFUI/views/shared is not cleared: consumer views and value files survive there.
    copy_payload("core", installdir, "SFSE/Plugins/OSF/UI/views/shared")

    local scripts = path.join(installdir, "Scripts")
    for _, name in ipairs({ "OSFUI_View", "OSFUI_Settings" }) do
        os.rm(path.join(scripts, name .. ".pex"))
        os.rm(path.join(scripts, "Source", name .. ".psc"))
    end
end

local function copy_host(target, required)
    local backend = config.get("browser_backend") or "webview2"
    assert(backend == "webview2" or backend == "cef", "Unknown browser backend")
    local uidata = path.join(target:installdir(), "SFSE", "Plugins", "OSF", "UI")
    local bindir = path.join(uidata, "bin")
    local broker = project.target("osfui-browser-broker")
    if not broker or not os.isfile(broker:targetfile()) then raise("OSF UI browser broker was not built") end
    os.mkdir(path.join(bindir, "broker"))
    os.cp(broker:targetfile(), path.join(bindir, "broker", "osfui_browser_broker.exe"))
    if backend == "cef" then
        local runtime = path.join(os.projectdir(), "build", "cef-host", "runtime")
        for _, name in ipairs({"osfui_cef_host.exe", "osfui_cef_host.dll", "libcef.dll", "cef.lock.json", "runtime-manifest.json"}) do
            if not os.isfile(path.join(runtime, name)) then raise("CEF runtime is incomplete: " .. name) end
        end
        os.mkdir(path.join(bindir, "cef"))
        os.cp(path.join(runtime, "*"), path.join(bindir, "cef"))
    else
        local host = project.target("osfui-webview2-host")
        if not host or not os.isfile(host:targetfile()) then
            if required then raise("OSF UI WebView2 host was not built") end
            return
        end
        os.mkdir(bindir)
        os.cp(host:targetfile(), path.join(bindir, "osfui_webview2_host.exe"))
    end
    -- The DLL now owns the edition choice; remove the obsolete package selector on upgrade.
    os.rm(path.join(uidata, "backend.json"))
    cprint("${dim}deploying %s browser edition to %s ..", backend, uidata)
end

function deploy(target)
    if not (os.getenv("XSE_SF_MODS_PATH") or os.getenv("XSE_SF_GAME_PATH")) then return end
    local projectdir = os.projectdir()
    local files = {}
    for _, source in pairs(payload_files("core")) do table.insert(files, path.join(projectdir, source)) end
    table.sort(files)
    depend.on_changed(function()
        sync_data(target)
        cprint("${dim}deploying owned OSF/UI paths and osfui schema to %s ..", target:installdir())
    end, { files = files, values = files, dependfile = target:dependfile("osfui_data_deploy") })
    copy_host(target, false)
end

function install(target)
    sync_data(target)
    copy_host(target, true)
end
