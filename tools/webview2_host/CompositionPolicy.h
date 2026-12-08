#pragma once

#include "BrowserContentPolicy.h"

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace osfui::webview2
{
	// On NVIDIA, WebView2 158 uses less memory for layered views with Ganesh GPU
	// rasterization and Windows composition of the browser's outer UI layer.
	inline constexpr std::wstring_view kNvidia158CompositionOptions =
		L"--enable-features=DelegatedCompositing:mode/limit_to_ui --disable-skia-graphite";

	// Release versions have four numeric components; preview versions carry a channel suffix.
	[[nodiscard]] constexpr bool UseNvidia158Composition(std::string_view version, std::uint32_t vendorId)
	{
		constexpr std::uint32_t nvidiaVendorId = 0x10DE;
		return vendorId == nvidiaVendorId && version.starts_with("158.") &&
			std::ranges::count(version, '.') == 3 && !version.ends_with('.') &&
			version.find("..") == version.npos &&
			version.find_first_not_of("0123456789.") == version.npos;
	}

	[[nodiscard]] inline std::wstring CompositionBrowserArguments(bool useNvidia158Composition)
	{
		auto arguments = browser::WebViewBrowserArguments();
		if (useNvidia158Composition) {
			arguments += L' ';
			arguments += kNvidia158CompositionOptions;
		}
		return arguments;
	}
}
