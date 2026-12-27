#pragma once

#include <cstdint>

namespace OSFUI
{
	// tools/package.ps1 reads the first release version for Starfield.
#if !defined(OSFUI_GAME_SKYRIM)
	inline constexpr const char* kPluginName = "OSF UI";
	inline constexpr const char* kGameName = "Starfield";
	inline constexpr const wchar_t* kStorageDirName = L"OSFUI";
	inline constexpr const char* kWebView2HostLogName = "OSF UI.webview2-host.log";
	inline constexpr const char* kCefHostLogName = "OSF UI.cef-host.log";
	inline constexpr const char* kOsfuiReleaseVersion = "2.1.1";
	inline constexpr std::uint32_t kOsfuiReleaseVersionPatch = 1;
#else
	inline constexpr const char* kPluginName = "OSK UI";
	inline constexpr const char* kGameName = "Skyrim";
	inline constexpr const wchar_t* kStorageDirName = L"OSKUI";
	inline constexpr const char* kWebView2HostLogName = "OSK UI.webview2-host.log";
	inline constexpr const char* kCefHostLogName = "OSK UI.cef-host.log";
	inline constexpr const char* kOsfuiReleaseVersion = "2.1.2";
	inline constexpr std::uint32_t kOsfuiReleaseVersionPatch = 2;
#endif
	// Numeric release parts used by the Papyrus version surface.
	inline constexpr std::uint32_t kOsfuiReleaseVersionMajor = 2;
	inline constexpr std::uint32_t kOsfuiReleaseVersionMinor = 1;

	// Wire value of payload.protocolVersion.
	inline constexpr std::uint32_t kBridgeProtocolVersion = 2;
}
