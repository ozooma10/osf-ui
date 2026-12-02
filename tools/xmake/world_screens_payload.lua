-- Compile the extension script, then copy the extension payload into the target's install dir.
-- Builds stage only when deploying (a deploy path is set); `xmake install` always stages.
function stage(target, installing)
    if not installing and not (os.getenv("XSE_SF_MODS_PATH") or os.getenv("XSE_SF_GAME_PATH")) then return end
    os.execv("pwsh", {"-NoProfile", "-File", path.join(os.projectdir(),"tools","build-papyrus.ps1"), "-WorldScreens"})
    import("runtime_payload", {rootdir=os.scriptdir()}).copy_payload("worldScreens", target:installdir())
end
