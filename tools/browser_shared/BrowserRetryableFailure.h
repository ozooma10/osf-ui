#pragma once

#include <cstdint>
#include <string_view>

namespace osfui::browser
{
	// Failure stages a replacement helper can repair. The plugin schedules recovery from this; the
	// WebView2 host escalates a capture-callback error immediately instead of tolerating it.
	// Raw HRESULTs avoid a COM dependency in tests.
	[[nodiscard]] constexpr bool IsRetryableFailure(std::string_view a_stage, std::uint32_t a_code)
	{
		if (a_stage == "host-connection") return true;
		if (a_stage != "capture-ring" && a_stage != "capture-frame" &&
			a_stage != "capture-signal" && a_stage != "capture-recreate" &&
			a_stage != "capture-resize" && a_stage != "capture-setup" &&
			a_stage != "cef-graphics" && a_stage != "graphics-init") return false;
		switch (a_code) {
		case 0x8007000Eu: // E_OUTOFMEMORY
		case 0x887A0005u: // DXGI_ERROR_DEVICE_REMOVED (helper device only)
		case 0x887A0007u: // DXGI_ERROR_DEVICE_RESET
		case 0x887A0020u: // DXGI_ERROR_DRIVER_INTERNAL_ERROR
		case 0x800705B4u: // ERROR_TIMEOUT: the helper's GPU copy stalled behind the game's own work
			return true;
		default:
			return false;
		}
	}
}
