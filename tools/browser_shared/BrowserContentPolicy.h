#pragma once

#include "BrowserBackend.h"
#include "BrowserRemoteUri.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace osfui::browser
{
	// The host selects this role before creating a controller/browser and never
	// changes it. URLs cannot grant a remote document access to local assets/IPC.
	[[nodiscard]] inline bool IsAllowedContentDocument(bool remote, std::wstring_view uri,
		std::wstring_view mod, std::wstring_view view, bool child = false)
	{
		if (remote) return IsAllowedRemoteNavigationUri(uri) ||
			EqualsAsciiCaseInsensitive(uri, L"about:blank") ||
			(child && EqualsAsciiCaseInsensitive(uri, L"about:srcdoc"));
		return IsTrustedViewDocumentUri(uri, kViewHost, mod, view) ||
			(child && IsAllowedBlankFrameUri(uri));
	}

	[[nodiscard]] inline bool IsAllowedContentResource(bool remote, std::wstring_view uri)
	{
		if (!remote) return IsAllowedViewResourceUri(uri, kViewHost);
		if (IsAllowedRemoteNavigationUri(uri)) return true;
		// These carry in-memory bytes, never OSF UI's virtual asset mapping.
		if (EqualsAsciiCaseInsensitive(uri.substr(0, 5), L"data:")) return true;
		return EqualsAsciiCaseInsensitive(uri.substr(0, 5), L"blob:") &&
			IsAllowedRemoteNavigationUri(uri.substr(5));
	}

	[[nodiscard]] constexpr bool CanCreateContentView(bool remoteMode, bool remoteContent, bool legacy)
	{
		return !remoteContent || (remoteMode && !legacy);
	}

	[[nodiscard]] inline std::filesystem::path RemoteProfilePath(const std::filesystem::path& localRoot, Backend backend)
	{
		return localRoot / "browser" / BackendName(backend);
	}

	struct ChromiumSwitch
	{
		std::string_view name, value; // value empty for a plain flag
	};

	// The one Chromium switch list both engines apply. CEF appends each switch
	// to its command line; WebView2 receives WebViewBrowserArguments().
	[[nodiscard]] inline std::vector<ChromiumSwitch> ChromiumSwitches(bool remoteMode, Backend backend)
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
		};
		if (remoteMode) switches.push_back({ "autoplay-policy", "no-user-gesture-required" });
		else switches.insert(switches.end(), {
			// Local documents get no network egress: every non-loopback request fails.
			{ "proxy-server", "http://osfui-egress.invalid:9" },
			{ "proxy-bypass-list", "<-loopback>" },
			{ "host-resolver-rules", "MAP * ~NOTFOUND" },
		});
		// CEF only: stop the bundled Chromium's own background fetches and
		// component updater. WebView2's runtime is serviced by Edge, which owns
		// those components; disabling them there is untested, so it is not applied.
		if (backend == Backend::Cef) switches.insert(switches.end(), {
			{ "disable-background-networking", {} },
			{ "disable-component-update", {} },
		});
		return switches;
	}

	[[nodiscard]] inline std::wstring WebViewBrowserArguments(bool remoteMode)
	{
		std::wstring args;
		for (const auto& [name, value] : ChromiumSwitches(remoteMode, Backend::WebView2)) {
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
