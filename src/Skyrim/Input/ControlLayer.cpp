#include "Input/ControlLayer.h"

#include "Core/Log.h"
#include "RE/C/ControlMap.h"
#include "RE/U/UserEvents.h"

namespace OSFUI
{
	namespace
	{
		bool g_engaged{ false };
		bool g_textInputHeld{ false };

		using UEFlag = RE::UserEvents::USER_EVENT_FLAG;

		constexpr UEFlag kBlockedControls = static_cast<UEFlag>(
			static_cast<std::uint32_t>(UEFlag::kMovement) |
			static_cast<std::uint32_t>(UEFlag::kLooking) |
			static_cast<std::uint32_t>(UEFlag::kActivate) |
			static_cast<std::uint32_t>(UEFlag::kMenu) |
			static_cast<std::uint32_t>(UEFlag::kConsole) |
			static_cast<std::uint32_t>(UEFlag::kPOVSwitch) |
			static_cast<std::uint32_t>(UEFlag::kFighting) |
			static_cast<std::uint32_t>(UEFlag::kSneaking) |
			static_cast<std::uint32_t>(UEFlag::kMainFour) |
			static_cast<std::uint32_t>(UEFlag::kWheelZoom) |
			static_cast<std::uint32_t>(UEFlag::kJumping) |
			static_cast<std::uint32_t>(UEFlag::kVATS));
	}

	void ControlLayer::Apply(bool a_engage)
	{
		if (a_engage == g_engaged) return;

		auto* controlMap = RE::ControlMap::GetSingleton();
		if (!controlMap) {
			static std::once_flag once;
			Log::WarnOnce(once, "ControlLayer: RE::ControlMap unavailable; retrying next tick");
			return;
		}

		if (a_engage) {
			controlMap->ToggleControls(kBlockedControls, false, false);
			if (!g_textInputHeld) {
				controlMap->AllowTextInput(true);
				g_textInputHeld = true;
			}
			REX::DEBUG("ControlLayer: Skyrim controls disabled and text input enabled");
		} else {
			controlMap->ToggleControls(kBlockedControls, true, false);
			if (g_textInputHeld) {
				controlMap->AllowTextInput(false);
				g_textInputHeld = false;
			}
			REX::DEBUG("ControlLayer: Skyrim controls restored");
		}
		g_engaged = a_engage;
	}
}
