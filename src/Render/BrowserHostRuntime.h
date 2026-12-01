#pragma once

#include "BrowserBackend.h"
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>

namespace OSFUI
{
    struct BrowserHostLayout
    {
        std::filesystem::path executable;
        std::string profile;
        std::string log;
    };

    // MO2's USVFS hides shipped files from helpers launched outside the game process.
    bool UsesVirtualFilesystem();
    // SmartScreen can silently block an Explorer launch of an executable carrying this zone stream.
    bool HasMarkOfTheWeb(const std::filesystem::path& file);

    BrowserHostLayout HostLayout(osfui::browser::Backend backend, const std::filesystem::path& dataDir);
    // Detached hosts must see the same physical directory as the game, including
    // when an app-container filesystem context redirects LocalAppData.
    std::filesystem::path ResolveBrowserStorageRoot(const std::filesystem::path& root);
    bool ValidateHostPayload(osfui::browser::Backend backend, const std::filesystem::path& executable,
        std::string& error);
    // Real installs launch helpers in place. Under MO2 each launches from its mod folder when one
    // unmarked folder backs it, otherwise from a versioned local copy.
    std::optional<std::filesystem::path> PrepareHostExecutable(osfui::browser::Backend backend,
        const std::filesystem::path& source, const std::filesystem::path& localRoot);
    std::optional<std::filesystem::path> PrepareBrowserBroker(const std::filesystem::path& dataDir,
        const std::filesystem::path& localRoot);
    // Call only after the helper launched from hostExe has connected; older copies are no longer needed.
    // A stop request skips the remaining copy roots; an interrupted root is retried next launch.
    void PruneBrowserRuntimeCopies(const std::filesystem::path& localRoot,
        const std::filesystem::path& hostExe, const std::filesystem::path& brokerExe,
        std::stop_token stop = {});
}
