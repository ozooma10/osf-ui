#pragma once

#include <atomic>

#if defined(OSFUI_GAME_SKYRIM)
#	include "RE/M/MenuOpenCloseEvent.h"
#	include "RE/U/UI.h"
#else
#	include "RE/E/Events.h"
#	include "RE/U/UI.h"
#endif

namespace OSFUI
{
	class MenuEventSink final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		// First runtime tick after data load.
		static bool Install();

#if defined(OSFUI_GAME_SKYRIM)
		RE::BSEventNotifyControl ProcessEvent(
			const RE::MenuOpenCloseEvent* a_event,
			RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override;
#else
		RE::BSEventNotifyControl ProcessEvent(
			const RE::MenuOpenCloseEvent& a_event,
			RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override;
#endif

		// Any thread.
		[[nodiscard]] static bool ChargenOpen();
		[[nodiscard]] static bool TransitionOpen();
		static bool SurfaceBlocked();

	private:
		MenuEventSink() = default;

		static MenuEventSink    s_instance;
		static std::atomic_bool s_chargenOpen;
		static std::atomic_bool s_loadingOpen;
		static std::atomic_bool s_mainMenuOpen;
	};
}
