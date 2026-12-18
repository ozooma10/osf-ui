// No-op stubs for Starfield v1 compatibility layer on Skyrim (OSK UI ships v2 only).

#include "Compat/V1/LegacyBridge.h"
#include "Compat/V1/LegacyViews.h"
#include "Compat/V1/PapyrusAdapter.h"

namespace OSFUI::Compat::V1
{
	void DiscoverViews(ViewManager&) {}
	void Initialize() {}
	void Pump() {}

	namespace Papyrus
	{
		void RegisterEndpoints(MessageBridge&, std::function<bool(std::string_view)>) {}
		void CloseView(MessageBridge&, std::string_view) {}
		void ReplayState(MessageBridge&, std::string_view) {}
		void Pump(MessageBridge&, const std::vector<std::string>&, bool, std::chrono::steady_clock::time_point) {}
	}
}
