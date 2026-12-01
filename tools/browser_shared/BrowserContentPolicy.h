#pragma once

#include "BrowserBackend.h"
#include "BrowserLocalUri.h"

#include <string>
#include <string_view>
#include <vector>

namespace osfui::browser
{
	// A view loads only its own trusted documents; child frames may also be blank.
	[[nodiscard]] inline bool IsAllowedContentDocument(std::wstring_view uri,
		std::wstring_view mod, std::wstring_view view, bool child = false)
	{
		return IsTrustedViewDocumentUri(uri, kViewHost, mod, view) ||
			(child && IsAllowedBlankFrameUri(uri));
	}

	struct ChromiumSwitch
	{
		std::string_view name, value; // value empty for a plain flag
	};

	// The one Chromium switch list both engines apply. CEF appends each switch
	// to its command line; WebView2 receives WebViewBrowserArguments().
	[[nodiscard]] inline std::vector<ChromiumSwitch> ChromiumSwitches(Backend backend)
	{
		std::vector<ChromiumSwitch> switches{
			// Offscreen capture: never throttle or occlude a document the game shows.
			{ "disable-backgrounding-occluded-windows", {} },
			{ "disable-renderer-backgrounding", {} },
			{ "disable-features", "CalculateNativeWinOcclusion,ApplyNativeOcclusionToCompositor,"
				"WindowsScrollingPersonality,PercentBasedScrolling" },
			// No transport that bypasses the proxy below.
			{ "disable-quic", {} },
			{ "force-webrtc-ip-handling-policy", "disable_non_proxied_udp" },
			// Local documents get no network egress: every non-loopback request fails.
			{ "proxy-server", "http://osfui-egress.invalid:9" },
			{ "proxy-bypass-list", "<-loopback>" },
			{ "host-resolver-rules", "MAP * ~NOTFOUND" },
		};
		// CEF only: stop the bundled Chromium's own background fetches and
		// component updater. WebView2's runtime is serviced by Edge, which owns
		// those components; disabling them there is untested, so it is not applied.
		if (backend == Backend::Cef) switches.insert(switches.end(), {
			{ "disable-background-networking", {} },
			{ "disable-component-update", {} },
		});
		return switches;
	}

	[[nodiscard]] inline std::wstring WebViewBrowserArguments()
	{
		std::wstring args;
		for (const auto& [name, value] : ChromiumSwitches(Backend::WebView2)) {
			if (!args.empty()) args += L' ';
			args += L"--";
			args.append(name.begin(), name.end()); // ASCII
			if (value.empty()) continue;
			const bool quote = value.find_first_of(" <>*") != value.npos;
			args += quote ? L"=\"" : L"=";
			args.append(value.begin(), value.end());
			if (quote) args += L'"';
		}
		return args;
	}
}
