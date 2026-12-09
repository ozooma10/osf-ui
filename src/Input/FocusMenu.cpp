#include "Input/FocusMenu.h"

#include "RE/B/BSFixedString.h"
#include "RE/U/UI.h"
#include "RE/U/UIMessageQueue.h"

#include <atomic>

namespace OSFUI
{
	namespace
	{
		bool g_registered{ false };
		std::atomic_bool g_gamepadCapture{ false }; // Engine input callbacks also read the capture gate.

		const RE::BSFixedString& MenuName()
		{
			// Process lifetime: a BSFixedString destructor calls the engine.
			static auto* const name = new RE::BSFixedString(FocusMenu::MENU_NAME.data());
			return *name;
		}

		void StopEvent(const RE::InputEvent* a_event)
		{
			const_cast<RE::InputEvent*>(a_event)->status = RE::InputEvent::Status::kStop;
		}
	}

	FocusMenu::FocusMenu()
	{
		menuName = MENU_NAME.data();
		// No ShowCursor (engine arrow would freeze at centre), no kModal (blacks out the world),
		// no kPausesGame (SimPause drives the pause counter directly).
		flags = 0;
		flagsUpdated = true;
	}

	RE::UI_MESSAGE_RESULT FocusMenu::ProcessMessage(RE::UIMessageData& a_message)
	{
		// Base answers kIgnore to kShow without a movie, refusing stack admission.
		// Everything else must reach the base: skipping kHide desyncs UI::menuArray.
		if (a_message.type == RE::UI_MESSAGE_TYPE::kShow) {
			return RE::UI_MESSAGE_RESULT::kHandled;
		}
		return RE::IMenu::ProcessMessage(a_message);
	}

	void FocusMenu::OnThumbstickEvent(const RE::ThumbstickEvent* a_event)
	{
		if (a_event && g_gamepadCapture.load(std::memory_order_relaxed)) {
			StopEvent(reinterpret_cast<const RE::InputEvent*>(a_event));
		}
	}

	void FocusMenu::OnButtonEvent(const RE::ButtonEvent* a_event)
	{
		if (a_event && a_event->deviceType == RE::InputEvent::DeviceType::kGamepad &&
			g_gamepadCapture.load(std::memory_order_relaxed)) {
			StopEvent(a_event);
		}
	}

	RE::Scaleform::Ptr<RE::IMenu> FocusMenu::Creator()
	{
		// Engine kShow (UI::ProcessMessages, Starfield.exe 1.16.244 +2540D28..+2540D40) adopts
		// the returned raw IMenu* without AddRef and immediately releases the temporary Ptr<IMenu>.
		// Native menu factories (e.g. +15E1FCA, +1666FE1) return refCount == 2 (ctor 1 + Ptr AddRef 1),
		// balancing to refCount == 1 in UI::menuMap. Do NOT use Scaleform::make_shared here: returning
		// refCount == 1 frees FocusMenu immediately upon Creator() return and UAFs BSScaleformMovieLoadTask.
		return RE::Scaleform::Ptr<RE::IMenu>{ new FocusMenu() };
	}

	bool FocusMenu::Register()
	{
		if (g_registered) {
			return true;
		}
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			REX::ERROR("FocusMenu: RE::UI singleton null; cannot register (focus menu inert)");
			return false;
		}
		if (!ui->IsMenuRegistered(MenuName())) {
			// Starfield 1.16.244 UI::RegisterMenu (ID 130463) spills into the 5th stack arg slot
			// [rsp+0x28] (CommonLibSF fix 8616670). Pass the 5th dummy slot explicitly until
			// OSF UI's vendored commonlibsf submodule is updated past 2ff72a5.
			using RegisterMenu_t = void (*)(RE::UI*, const char*, bool, RE::UI::UIMenuEntry::Create_t*, std::uint64_t);
			static REL::Relocation<RegisterMenu_t> registerMenu{ RE::ID::UI::RegisterMenu };
			registerMenu(ui, MENU_NAME.data(), true, &FocusMenu::Creator, 0);
		}
		if (!ui->IsMenuRegistered(MenuName())) {
			REX::ERROR("FocusMenu: RegisterMenu('{}') did not take; focus menu inert", MENU_NAME);
			return false;
		}
		g_registered = true;
		REX::INFO("FocusMenu: registered '{}' (movie-less GameMenuBase; opens only when the overlay does)", MENU_NAME);
		return true;
	}

	bool FocusMenu::IsRegistered()
	{
		return g_registered;
	}

	bool FocusMenu::IsOpenInEngine()
	{
		if (!g_registered) {
			return false;
		}
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			return false;
		}
		for (const auto& menu : ui->menuArray) {
			if (menu && menu->menuName == MENU_NAME) {
				return true;
			}
		}
		return false;
	}

	void FocusMenu::SetGamepadCapture(bool a_capture)
	{
		if (g_gamepadCapture.exchange(a_capture, std::memory_order_relaxed) != a_capture) {
			REX::DEBUG("FocusMenu: gamepad capture gate {}", a_capture ? "ON" : "off");
		}
	}

	void FocusMenu::Open()
	{
		if (!g_registered) {
			return;
		}
		if (auto* queue = RE::UIMessageQueue::GetSingleton()) {
			queue->AddMessage(MenuName(), RE::UI_MESSAGE_TYPE::kShow);
			REX::DEBUG("FocusMenu: open requested ('{}' kShow)", MENU_NAME);
		} else {
			REX::WARN("FocusMenu: UIMessageQueue singleton null; cannot open");
		}
	}

	void FocusMenu::Close()
	{
		if (!g_registered) {
			return;
		}
		if (auto* queue = RE::UIMessageQueue::GetSingleton()) {
			queue->AddMessage(MenuName(), RE::UI_MESSAGE_TYPE::kHide);
			REX::DEBUG("FocusMenu: close requested ('{}' kHide)", MENU_NAME);
		}
	}
}
