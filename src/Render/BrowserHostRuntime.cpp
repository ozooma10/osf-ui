#include "Render/BrowserHostRuntime.h"
#include "Views/ViewCache.h"
#include "Core/Utf8Path.h"
#include "Core/Version.h"
#include <format>
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOMINMAX
#include <Windows.h>

namespace OSFUI
{
    bool UsesVirtualFilesystem() { return ::GetModuleHandleW(L"usvfs_x64.dll") != nullptr; }

    bool HasMarkOfTheWeb(const std::filesystem::path& file)
    {
        return ::GetFileAttributesW((file.native() + L":Zone.Identifier").c_str()) != INVALID_FILE_ATTRIBUTES;
    }

    namespace
    {
        // USVFS redirects the open but not handle path queries, so the kernel reports the backing file.
        std::optional<std::filesystem::path> BackingFile(const std::filesystem::path& file, bool directory = false)
        {
            const HANDLE handle = ::CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE) return std::nullopt;
            std::wstring buffer(MAX_PATH, L'\0');
            DWORD length = 0;
            for (int attempt = 0; attempt < 2; ++attempt) {
                length = ::GetFinalPathNameByHandleW(handle, buffer.data(), static_cast<DWORD>(buffer.size()),
                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
                if (length < buffer.size()) break;
                buffer.resize(length);
            }
            ::CloseHandle(handle);
            if (!length || length >= buffer.size()) return std::nullopt;
            buffer.resize(length);
            if (buffer.starts_with(LR"(\\?\UNC\)")) return LR"(\\)" + buffer.substr(8);
            if (buffer.starts_with(LR"(\\?\)")) return buffer.substr(4);
            return buffer;
        }

        bool SamePath(const std::filesystem::path& a, const std::filesystem::path& b)
        {
            return ::_wcsicmp(a.lexically_normal().c_str(), b.lexically_normal().c_str()) == 0;
        }

        // The one real folder backing every file of a virtual tree. MO2 can merge files from several
        // mods (or overwrite) into one virtual folder; any split, or a tree that is not redirected, is rejected.
        std::optional<std::filesystem::path> BackingFolder(const std::filesystem::path& root, std::string& why)
        {
            std::filesystem::path backing;
            std::size_t files = 0;
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(ec)) continue;
                const auto relative = it->path().lexically_relative(root);
                const auto real = BackingFile(it->path());
                if (!real) {
                    why = std::format("cannot resolve {} ({})", Utf8Path(relative), ::GetLastError());
                    return std::nullopt;
                }
                auto candidate = *real;
                for (auto part = relative.begin(); part != relative.end(); ++part) candidate = candidate.parent_path();
                if (!SamePath(candidate / relative, *real)) {
                    why = std::format("{} resolves to a different name ({})", Utf8Path(relative), Utf8Path(*real));
                    return std::nullopt;
                }
                if (backing.empty()) backing = candidate;
                else if (!SamePath(backing, candidate)) {
                    why = std::format("{} comes from {}, not {}", Utf8Path(relative), Utf8Path(candidate), Utf8Path(backing));
                    return std::nullopt;
                }
                ++files;
            }
            if (ec) {
                why = "cannot list " + Utf8Path(root) + " (" + ec.message() + ")";
                return std::nullopt;
            }
            if (!files) {
                why = "no files under " + Utf8Path(root);
                return std::nullopt;
            }
            // An unredirected result could be a future USVFS hiding the backing path; the copy stays safe.
            if (SamePath(backing, root)) {
                why = "files were not redirected";
                return std::nullopt;
            }
            return backing;
        }

        // Launch straight from the MO2 mod folder when one folder backs the whole tree. The broker starts
        // the host through Explorer, where a Mark-of-the-Web executable can meet a SmartScreen prompt
        // hidden behind the game; local copies are written by streaming and never carry the mark.
        std::optional<std::filesystem::path> InPlace(const std::filesystem::path& root,
            const std::filesystem::path& executable, std::string_view label)
        {
            const auto started = ::GetTickCount64();
            std::string why;
            auto backing = BackingFolder(root, why);
            if (backing && HasMarkOfTheWeb(*backing / executable)) {
                why = Utf8Path(executable) + " carries Mark-of-the-Web";
                backing.reset();
            }
            if (!backing) {
                REX::WARN("{} cannot launch from its MO2 mod folder ({}); using a local copy", label, why);
                return std::nullopt;
            }
            REX::INFO("{} launches in place from {} ({} ms)", label, Utf8Path(*backing), ::GetTickCount64() - started);
            return backing;
        }

        // Real installs launch in place (CreateProcess does not consult Mark-of-the-Web). Under MO2 a
        // helper launches from its mod folder or else a versioned local copy; separate generations
        // never replace files a running helper still holds.
        std::optional<std::filesystem::path> StageHelper(const std::filesystem::path& folder,
            const std::filesystem::path& executable, const std::filesystem::path& cacheRoot,
            std::string_view salt, std::string_view label)
        {
            if (!UsesVirtualFilesystem()) return folder / executable;
            if (const auto backing = InPlace(folder, executable, label)) return *backing / executable;
            std::string error;
            const auto prepared = ViewCache::Prepare(folder, cacheRoot, salt,
                std::format("{}-{}", ::GetCurrentProcessId(), ::GetTickCount64()), error);
            if (!prepared) {
                REX::ERROR("{} preparation failed: {}", label, error);
                return std::nullopt;
            }
            REX::INFO("{} {} at {}", label, prepared->reused ? "reused" : "prepared", Utf8Path(prepared->generation));
            const auto staged = prepared->generation / executable;
            if (HasMarkOfTheWeb(staged) && !::DeleteFileW((staged.native() + L":Zone.Identifier").c_str())) {
                REX::WARN("{} copy carries Mark-of-the-Web and stripping it failed ({}); SmartScreen may "
                          "silently block its launch", label, ::GetLastError());
            }
            return staged;
        }

        void PruneCopies(const std::filesystem::path& root, const std::filesystem::path& keep, std::string_view label)
        {
            const auto result = ViewCache::Scavenge(root, keep);
            if (result.removed) REX::INFO("Removed {} old {} cop{}", result.removed, label, result.removed == 1 ? "y" : "ies");
            if (result.failed) REX::WARN("{} old {} cop{} still in use; retrying next launch", result.failed, label, result.failed == 1 ? "y" : "ies");
        }
    }

    std::filesystem::path ResolveBrowserStorageRoot(const std::filesystem::path& root)
    {
        std::error_code ec;
        std::filesystem::create_directories(root, ec);
        if (!ec) {
            if (const auto physical = BackingFile(root, true)) {
                if (!SamePath(root, *physical))
                    REX::INFO("Browser storage resolves {} to {}", Utf8Path(root), Utf8Path(*physical));
                return *physical;
            }
        }
        // Keep the existing preparation error/retry path for inaccessible roots.
        return root;
    }

    BrowserHostLayout HostLayout(osfui::browser::Backend backend, const std::filesystem::path& dataDir)
    {
        if (backend == osfui::browser::Backend::Cef)
            return { dataDir / "bin" / "cef" / "osfui_cef_host.exe", "CEF", kCefHostLogName };
        return { dataDir / "bin" / "osfui_webview2_host.exe", "WebView2", kWebView2HostLogName };
    }

    std::optional<std::filesystem::path> PrepareBrowserBroker(const std::filesystem::path& dataDir,
        const std::filesystem::path& localRoot)
    {
        return StageHelper(dataDir / "bin" / "broker", "osfui_browser_broker.exe", localRoot / "browser-broker",
            "osfui-browser-broker-1", "Browser broker");
    }

    bool ValidateHostPayload(osfui::browser::Backend backend, const std::filesystem::path& executable, std::string& error)
    {
        std::error_code ec;
        const auto require = [&](const std::filesystem::path& path) {
            if (std::filesystem::is_regular_file(path, ec)) return true;
            error = "Browser runtime file is missing: " + Utf8Path(path) + ". Reinstall the complete selected OSF UI edition.";
            return false;
        };
        if (!require(executable)) return false;
        const auto bin = backend == osfui::browser::Backend::Cef ? executable.parent_path().parent_path() : executable.parent_path();
        if (!require(bin / "broker" / "osfui_browser_broker.exe")) return false;
        if (backend == osfui::browser::Backend::Cef) {
            for (const auto* name : { "osfui_cef_host.dll", "libcef.dll", "icudtl.dat", "resources.pak", "cef.lock.json" })
                if (!require(executable.parent_path() / name)) return false;
        }
        return true;
    }

    std::optional<std::filesystem::path> PrepareHostExecutable(osfui::browser::Backend backend,
        const std::filesystem::path& source, const std::filesystem::path& localRoot)
    {
        // The WebView2 helper's folder also holds the small broker; both stage as one tree.
        if (backend == osfui::browser::Backend::Cef)
            return StageHelper(source.parent_path(), source.filename(), localRoot / "cef-runtime",
                "osfui-cef-runtime-1", "CEF runtime");
        return StageHelper(source.parent_path(), source.filename(), localRoot / "webview2-runtime",
            "osfui-webview2-runtime-1", "WebView2 helper");
    }

    void PruneBrowserRuntimeCopies(const std::filesystem::path& localRoot,
        const std::filesystem::path& hostExe, const std::filesystem::path& brokerExe, std::stop_token stop)
    {
        // Keeps only the copies this launch uses; switching editions or leaving MO2 removes them all.
        const struct { const char* folder; std::filesystem::path keep; std::string_view label; } roots[] = {
            { "cef-runtime", hostExe.parent_path(), "CEF runtime" },
            { "webview2-runtime", hostExe.parent_path(), "WebView2 helper" },
            { "browser-broker", brokerExe.parent_path(), "browser broker" },
        };
        for (const auto& root : roots) {
            if (stop.stop_requested()) return;
            PruneCopies(localRoot / root.folder, root.keep, root.label);
        }
        if (stop.stop_requested()) return;
        // Earlier releases mirrored the WebView2 helper (and older versioned copies) into bin.
        std::error_code ec;
        const auto removed = std::filesystem::remove_all(localRoot / "bin", ec);
        if (ec) REX::WARN("Legacy WebView2 helper copy not removed ({}); retrying next launch", ec.message());
        else if (removed) REX::INFO("Removed legacy WebView2 helper copy");
    }

}
