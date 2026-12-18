#include "Input/ControlLayer.h"
#include "Skyrim/Input/InputPolicy.h"

#include "Core/Log.h"
#include "Input/OverlayInputHook.h"
#include "RE/B/BSInputDeviceManager.h"
#include "RE/B/BSWin32KeyboardDevice.h"
#include "RE/C/ControlMap.h"
#include "RE/U/UserEvents.h"
#include "REX/W32/DINPUT.h"

namespace OSFUI
{
	namespace
	{
		bool g_engaged{ false };
		Skyrim::ControlOwnership g_controls;
		bool g_textInputHeld{ false };
		bool g_keyboardNonExclusive{ false };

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

		void EnsureNonExclusiveKeyboard()
		{
			if (g_keyboardNonExclusive) {
				return;
			}
			auto* dm = RE::BSInputDeviceManager::GetSingleton();
			auto* kb = dm ? dm->GetKeyboard() : nullptr;
			HWND hwnd = OverlayInputHook::GameWindow();
			if (!kb || !hwnd) {
				return;
			}
			// CommonLibSSE-NG declares dInputDevice as IDirectInput8A*, runtime object is IDirectInputDevice8A*.
			auto* dev = reinterpret_cast<REX::W32::IDirectInputDevice8A*>(kb->GetRuntimeData().dInputDevice);
			if (!dev) {
				return;
			}
			constexpr std::uint32_t kNonExclusiveForegroundNoWinKey = 0x16u;
			(void)dev->Unacquire();
			const HRESULT hr = dev->SetCooperativeLevel(
				reinterpret_cast<REX::W32::HWND>(hwnd),
				kNonExclusiveForegroundNoWinKey);
			(void)dev->Acquire();
			if (SUCCEEDED(hr)) {
				g_keyboardNonExclusive = true;
				static std::once_flag s_logged;
				std::call_once(s_logged, []() {
					REX::INFO("ControlLayer: switched Skyrim keyboard DirectInput to non-exclusive (WM_KEYDOWN/IME enabled)");
				});
			} else {
				static std::once_flag s_warned;
				std::call_once(s_warned, [hr]() {
					REX::WARN("ControlLayer: keyboard SetCooperativeLevel(0x16) failed (0x{:08X})", static_cast<std::uint32_t>(hr));
				});
			}
		}
	}

	void ControlLayer::PrepareKeyboardCooperativeLevel()
	{
		EnsureNonExclusiveKeyboard();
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
			if (!g_keyboardNonExclusive) {
				EnsureNonExclusiveKeyboard();
			}
			const auto mask = g_controls.Capture(controlMap->GetRuntimeData().enabledControls.underlying(),
				static_cast<std::uint32_t>(kBlockedControls));
			if (mask) controlMap->ToggleControls(static_cast<UEFlag>(mask), false, false);
			if (!g_textInputHeld) {
				controlMap->AllowTextInput(true);
				g_textInputHeld = true;
			}
			REX::DEBUG("ControlLayer: Skyrim controls disabled and text input enabled");
		} else {
			if (const auto mask = g_controls.Release()) controlMap->ToggleControls(static_cast<UEFlag>(mask), true, false);
			if (g_textInputHeld) {
				controlMap->AllowTextInput(false);
				g_textInputHeld = false;
			}
			REX::DEBUG("ControlLayer: Skyrim controls restored");
		}
		g_engaged = a_engage;
	}
}
