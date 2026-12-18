#include "Input/MenuEventSink.h"

#include "API/PapyrusApi.h"
#include "Core/Log.h"
#include "Input/FocusMenu.h"
#include "RE/C/Console.h"
#include "RE/L/LoadingMenu.h"
#include "RE/M/MainMenu.h"
#include "RE/R/RaceSexMenu.h"
#include "Runtime/Runtime.h"

namespace OSFUI
{
	MenuEventSink    MenuEventSink::s_instance;
	std::atomic_bool MenuEventSink::s_chargenOpen{ false };
	std::atomic_bool MenuEventSink::s_loadingOpen{ false };
	std::atomic_bool MenuEventSink::s_mainMenuOpen{ false };

	bool MenuEventSink::Install()
	{
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			REX::ERROR("MenuEventSink: RE::UI singleton is null; menu events unavailable");
			return false;
		}
		ui->AddEventSink<RE::MenuOpenCloseEvent>(&s_instance);
		s_loadingOpen.store(ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME), std::memory_order_release);
		s_mainMenuOpen.store(ui->IsMenuOpen(RE::MainMenu::MENU_NAME), std::memory_order_release);
		const bool chargenOpen = ui->IsMenuOpen(RE::RaceSexMenu::MENU_NAME);
		s_chargenOpen.store(chargenOpen, std::memory_order_release);
		REX::INFO("MenuEventSink: registered for Skyrim MenuOpenCloseEvent (RaceSexMenu {})",
			chargenOpen ? "open" : "closed");
		return true;
	}

	RE::BSEventNotifyControl MenuEventSink::ProcessEvent(
		const RE::MenuOpenCloseEvent* a_event,
		RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
	{
		if (!a_event) return RE::BSEventNotifyControl::kContinue;

		const std::string_view name = a_event->menuName;
		if (name == RE::Console::MENU_NAME) {
			REX::INFO("MenuEventSink: console {}", a_event->opening ? "opened" : "closed");
		}
		if (name == RE::RaceSexMenu::MENU_NAME) {
			s_chargenOpen.store(a_event->opening, std::memory_order_release);
		}
		if (name == RE::LoadingMenu::MENU_NAME) {
			s_loadingOpen.store(a_event->opening, std::memory_order_release);
		}
		if (name == RE::MainMenu::MENU_NAME) {
			const bool wasOpen = s_mainMenuOpen.exchange(a_event->opening, std::memory_order_acq_rel);
			if (a_event->opening && !wasOpen) {
				API::Papyrus::OnMainMenuOpened();
			}
		}

		return RE::BSEventNotifyControl::kContinue;
	}

	bool MenuEventSink::TransitionOpen()
	{
		return s_loadingOpen.load(std::memory_order_acquire) || s_mainMenuOpen.load(std::memory_order_acquire);
	}

	bool MenuEventSink::ChargenOpen()
	{
		return s_chargenOpen.load(std::memory_order_acquire);
	}

	bool MenuEventSink::SurfaceBlocked()
	{
		return true;
	}
}
