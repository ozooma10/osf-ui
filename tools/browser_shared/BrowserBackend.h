#pragma once

#include <string_view>

namespace osfui::browser
{
    enum class Backend { WebView2, Cef };

    constexpr std::string_view BackendName(Backend backend)
    {
        return backend == Backend::Cef ? "cef" : "webview2";
    }
}
