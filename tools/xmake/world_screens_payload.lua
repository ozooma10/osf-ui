function build_papyrus()
    os.execv("pwsh", {"-NoProfile", "-File", path.join(os.projectdir(),"tools","build-papyrus.ps1"), "-WorldScreens"})
end
function install(target)
    import("runtime_payload", {rootdir=os.scriptdir()}).copy_payload("worldScreens", target:installdir())
end
