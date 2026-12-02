#include "Render/BrowserHostRuntime.h"
#include "Views/ViewCache.h"
#include <Windows.h>
#include <cassert>
#include <fstream>
#include <iostream>

int main()
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / std::format("osfui-storage-test-{}-{}", GetCurrentProcessId(), GetTickCount64());
    assert(!fs::exists(root));
    const auto physical = OSFUI::ResolveBrowserStorageRoot(root);
    assert(fs::is_directory(root) && fs::is_directory(physical));
    assert(fs::equivalent(root, physical));
    // Resolve the returned path again: it must remain stable outside the alias.
    assert(OSFUI::ResolveBrowserStorageRoot(physical) == physical);
    const auto child = root / L"\u00e9\u65e5\u672c";
    const auto resolvedChild = OSFUI::ResolveBrowserStorageRoot(child);
    assert(fs::equivalent(child, resolvedChild));
    { std::ofstream out(resolvedChild / "proof.txt"); out << "same-data"; }
    std::ifstream input(child / "proof.txt");
    std::string text;
    input >> text;
    assert(text == "same-data");
    input.close();
    // A file cannot become a storage directory; preserve the existing failure path.
    assert(OSFUI::ResolveBrowserStorageRoot(child / "proof.txt") == child / "proof.txt");

    // Every edition stages one helper tree. Outside MO2 the helpers launch in place.
    using osfui::browser::Backend;
    const auto bin = root / "data" / "bin";
    const auto host = bin / "osfui_webview2_host.exe";
    const auto local = root / "local";
    fs::create_directories(bin / "broker");
    { std::ofstream out(host); out << "host"; }
    { std::ofstream out(bin / "broker" / "osfui_browser_broker.exe"); out << "broker"; }
    assert(!OSFUI::UsesVirtualFilesystem());
    assert(OSFUI::PrepareHostExecutable(Backend::WebView2, host, local) == host);
    assert(OSFUI::PrepareBrowserBroker(root / "data", local) == bin / "broker" / "osfui_browser_broker.exe");
    assert(!fs::exists(local));

    // A copy is streamed, so a downloaded archive's Mark-of-the-Web never reaches the launched helper.
    { std::ofstream out(host.native() + L":Zone.Identifier"); out << "[ZoneTransfer]\nZoneId=3\n"; }
    assert(OSFUI::HasMarkOfTheWeb(host));
    std::string error;
    const auto staged = OSFUI::ViewCache::Prepare(bin, local / "webview2-runtime", "test", "1", error);
    assert(staged && error.empty());
    assert(fs::is_regular_file(staged->generation / "osfui_webview2_host.exe"));
    assert(!OSFUI::HasMarkOfTheWeb(staged->generation / "osfui_webview2_host.exe"));

    // Pruning keeps only this launch's copies and removes the legacy flat WebView2 mirror.
    for (const auto* dir : { "webview2-runtime/gen-old", "cef-runtime/gen-other", "browser-broker/gen-keep", "browser-broker/gen-old", "bin/1.1.0" })
        fs::create_directories(local / dir);
    { std::ofstream out(local / "bin" / "osfui_webview2_host.exe"); out << "legacy"; }
    // Shutdown's stop request skips cleanup that has not started yet.
    std::stop_source shutdown;
    shutdown.request_stop();
    OSFUI::PruneBrowserRuntimeCopies(local, staged->generation / "osfui_webview2_host.exe",
        local / "browser-broker" / "gen-keep" / "osfui_browser_broker.exe", shutdown.get_token());
    assert(fs::exists(local / "cef-runtime" / "gen-other") && fs::exists(local / "bin"));
    OSFUI::PruneBrowserRuntimeCopies(local, staged->generation / "osfui_webview2_host.exe",
        local / "browser-broker" / "gen-keep" / "osfui_browser_broker.exe");
    assert(fs::is_regular_file(staged->generation / "osfui_webview2_host.exe"));
    assert(fs::is_directory(local / "browser-broker" / "gen-keep"));
    for (const auto* gone : { "webview2-runtime/gen-old", "cef-runtime/gen-other", "browser-broker/gen-old", "bin" })
        assert(!fs::exists(local / gone));
    fs::remove_all(root);
    assert(!fs::exists(physical));
    std::cout << "browser_storage_tests: ok\n";
}
