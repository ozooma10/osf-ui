#include "Input/FocusMenu.h"

#include "Core/Log.h"
#include "RE/B/BSFixedString.h"
#include "RE/U/UI.h"
#include "RE/U/UIMessage.h"
#include "RE/U/UIMessageQueue.h"

#include <atomic>

namespace OSFUI
{
	namespace
	{
		bool g_registered{ false };
		std::atomic_bool g_gamepadCapture{ false };

		const RE::BSFixedString& MenuName()
		{
			// Process lifetime: BSFixedString destructor touches engine string pool.
			static auto* const name = new RE::BSFixedString(FocusMenu::MENU_NAME.data());
			return *name;
		}
	}

	FocusMenu::FocusMenu()
	{
		depthPriority = 10;
		// Keep UI in menu mode and block Skyrim's Escape pause menu while open, without
		// Scaleform cursor (HardwareCursor owns pointer) or kPausesGame (SimPause owns pause).
		menuFlags.set(
			RE::UI_MENU_FLAGS::kUsesMenuContext,
			RE::UI_MENU_FLAGS::kDisablePauseMenu,
			RE::UI_MENU_FLAGS::kTopmostRenderedMenu,
			RE::UI_MENU_FLAGS::kUsesCursor);
		inputContext = Context::kMenuMode;
	}

	RE::UI_MESSAGE_RESULTS FocusMenu::ProcessMessage(RE::UIMessage& a_message)
	{
		switch (*a_message.type) {
			case RE::UI_MESSAGE_TYPE::kShow:
				return RE::UI_MESSAGE_RESULTS::kHandled;
			case RE::UI_MESSAGE_TYPE::kHide:
				return RE::UI_MESSAGE_RESULTS::kHandled;
			default:
				return RE::IMenu::ProcessMessage(a_message);
		}
	}

	void FocusMenu::AdvanceMovie(float, std::uint32_t)
	{
		// Movie-less focus menu.
	}

	RE::IMenu* FocusMenu::Creator()
	{
		return new FocusMenu();
	}

	bool FocusMenu::Register()
	{
		if (g_registered) return true;
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			REX::ERROR("FocusMenu: RE::UI singleton null; cannot register");
			return false;
		}
		if (!ui->menuMap.contains(MenuName())) {
			ui->Register(MENU_NAME, &FocusMenu::Creator);
		}
		if (!ui->menuMap.contains(MenuName())) {
			REX::ERROR("FocusMenu: UI::Register('{}') did not take", MENU_NAME);
			return false;
		}
		g_registered = true;
		REX::INFO("FocusMenu: registered '{}' (movie-less Skyrim IMenu)", MENU_NAME);
		return true;
	}

	bool FocusMenu::IsRegistered()
	{
		return g_registered;
	}

	bool FocusMenu::IsOpenInEngine()
	{
		if (!g_registered) return false;
		auto* ui = RE::UI::GetSingleton();
		return ui && ui->IsMenuOpen(MENU_NAME);
	}

	void FocusMenu::SetGamepadCapture(bool a_capture)
	{
		if (g_gamepadCapture.exchange(a_capture, std::memory_order_relaxed) != a_capture) {
			REX::DEBUG("FocusMenu: gamepad capture gate {}", a_capture ? "ON" : "off");
		}
	}

	void FocusMenu::Open()
	{
		if (!g_registered) return;
		if (auto* queue = RE::UIMessageQueue::GetSingleton()) {
			queue->AddMessage(MenuName(), RE::UI_MESSAGE_TYPE::kShow, nullptr);
			REX::DEBUG("FocusMenu: open requested ('{}' kShow)", MENU_NAME);
		} else {
			REX::WARN("FocusMenu: UIMessageQueue singleton null; cannot open");
		}
	}

	void FocusMenu::Close()
	{
		if (!g_registered) return;
		if (auto* queue = RE::UIMessageQueue::GetSingleton()) {
			queue->AddMessage(MenuName(), RE::UI_MESSAGE_TYPE::kHide, nullptr);
			REX::DEBUG("FocusMenu: close requested ('{}' kHide)", MENU_NAME);
		}
	}
}
