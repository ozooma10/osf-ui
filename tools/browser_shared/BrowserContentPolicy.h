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
		// Offscreen capture: never throttle or occlude a document the game shows.
		// Combine all disabled Chromium features in one switch so callers like
		// CefCommandLine::AppendSwitchWithValue never overwrite an earlier entry.
		const std::string_view disableFeatures = backend == Backend::Cef
			? std::string_view{
				"CalculateNativeWinOcclusion,ApplyNativeOcclusionToCompositor,"
				"WindowsScrollingPersonality,PercentBasedScrolling,"
				"SkiaGraphite,SpareRendererForSitePerProcess,BackForwardCache,"
				"AudioServiceOutOfProcess,MediaRouter,OptimizationHints,"
				"Translate,AutofillServerCommunication" }
			: std::string_view{
				"CalculateNativeWinOcclusion,ApplyNativeOcclusionToCompositor,"
				"WindowsScrollingPersonality,PercentBasedScrolling" };

		std::vector<ChromiumSwitch> switches{
			{ "disable-backgrounding-occluded-windows", {} },
			{ "disable-renderer-backgrounding", {} },
			{ "disable-features", disableFeatures },
			// No transport that bypasses the proxy below.
			{ "disable-quic", {} },
			{ "force-webrtc-ip-handling-policy", "disable_non_proxied_udp" },
			// Local documents get no network egress: every non-loopback request fails.
			{ "proxy-server", "http://osfui-egress.invalid:9" },
			{ "proxy-bypass-list", "<-loopback>" },
			{ "host-resolver-rules", "MAP * ~NOTFOUND" },
		};
		// CEF only: strip desktop browser subsystems and Dawn/Graphite overhead on
		// the pinned Chromium 150 runtime. WebView2 uses Evergreen, which is serviced
		// by Edge and rejects or drifts on unsupported Chromium flags.
		if (backend == Backend::Cef) switches.insert(switches.end(), {
			{ "enable-features", "NetworkServiceInProcess" },
			{ "disable-skia-graphite", {} },
			{ "disable-background-networking", {} },
			{ "disable-component-update", {} },
			{ "disable-extensions", {} },
			{ "disable-speech-api", {} },
			{ "disable-notifications", {} },
			{ "disable-sync", {} },
			{ "disable-print-preview", {} },
			{ "disable-domain-reliability", {} },
			{ "no-pings", {} },
			{ "disable-breakpad", {} },
			{ "renderer-process-limit", "1" },
			{ "disk-cache-size", "1048576" },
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
