#include "BrowserContentPolicy.h"
#include "BrowserMessages.h"
#include "check.h"

#include <optional>
#include <set>
#include <string_view>

namespace
{
    std::optional<std::string_view> FindSwitchValue(
        const std::vector<osfui::browser::ChromiumSwitch>& a_switches,
        std::string_view a_name)
    {
        for (const auto& entry : a_switches) {
            if (entry.name == a_name) return entry.value;
        }
        return std::nullopt;
    }
}

int main()
{
    using namespace osfui::browser;
    for (const auto backend : {Backend::WebView2, Backend::Cef}) {
        auto hello = msg::FromJson<msg::Hello>(msg::ToJson(msg::Hello{
            .protocolVersion = kBrowserHostProtocolVersion, .runtimeVersion = "unrelated version text",
            .backend = std::string(BackendName(backend)) }));
        CHECK(msg::IsCompatibleHello(hello, backend));
        CHECK(!msg::IsCompatibleHello(hello, backend == Backend::Cef ? Backend::WebView2 : Backend::Cef));
        hello.protocolVersion = 12; // does not reset surviving pages on SetSession
        CHECK(!msg::IsCompatibleHello(hello, backend));
        hello.protocolVersion = 11; // no session identity on delayed commands
        CHECK(!msg::IsCompatibleHello(hello, backend));
        hello.protocolVersion = 10; // predates preferSharedMemory and Prisma navigation
        CHECK(!msg::IsCompatibleHello(hello, backend));

        std::set<std::string_view> seenNames;
        for (const auto& entry : ChromiumSwitches(backend)) {
            CHECK(seenNames.insert(entry.name).second);
        }
    }
    CHECK(!msg::IsCompatibleHello(msg::FromJson<msg::Hello>(nlohmann::json::object()), Backend::WebView2));

    const auto cefSwitches = ChromiumSwitches(Backend::Cef);
    CHECK(FindSwitchValue(cefSwitches, "disable-skia-graphite").has_value());
    CHECK(FindSwitchValue(cefSwitches, "renderer-process-limit") == std::optional<std::string_view>{ "1" });
    const auto cefEnableFeatures = FindSwitchValue(cefSwitches, "enable-features");
    CHECK(cefEnableFeatures && cefEnableFeatures->find("NetworkServiceInProcess") != std::string_view::npos);
    const auto cefDisableFeatures = FindSwitchValue(cefSwitches, "disable-features");
    CHECK(cefDisableFeatures &&
        cefDisableFeatures->find("CalculateNativeWinOcclusion") != std::string_view::npos &&
        cefDisableFeatures->find("SkiaGraphite") != std::string_view::npos &&
        cefDisableFeatures->find("SpareRendererForSitePerProcess") != std::string_view::npos);

    const auto wv2Switches = ChromiumSwitches(Backend::WebView2);
    CHECK(!FindSwitchValue(wv2Switches, "disable-skia-graphite").has_value());
    CHECK(!FindSwitchValue(wv2Switches, "disable-extensions").has_value());
    CHECK(!FindSwitchValue(wv2Switches, "enable-features").has_value());
    const auto wv2DisableFeatures = FindSwitchValue(wv2Switches, "disable-features");
    CHECK(wv2DisableFeatures && wv2DisableFeatures->find("SkiaGraphite") == std::string_view::npos);

    std::printf("browser_backend_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
