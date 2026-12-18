#include "OSFUI.h"
#include "API/BridgeApi.h"

namespace
{
	void* RequestUiApiImpl(const char* a_exportName, std::uint32_t a_version, std::uint32_t* a_outVersion) noexcept
	{
		if (a_outVersion) *a_outVersion = 0;
		if (!OSFUI::API::Supports(OSFUI::API::kVersion, a_version)) {
			REX::WARN("{}: refused version {:#x}; runtime is {:#x}",
				a_exportName, a_version, OSFUI::API::kVersion);
			return nullptr;
		}
		if (a_outVersion) *a_outVersion = OSFUI::API::kVersion;
		return static_cast<OSFUI::API::IUI*>(&OSFUI::API::BridgeApi::Get());
	}
}

extern "C"
#ifdef _WIN32
__declspec(dllexport)
#endif
#if defined(OSFUI_GAME_SKYRIM)
void* OSKUI_RequestAPI(
	std::uint32_t a_version, std::uint32_t* a_outVersion) noexcept
{
	return RequestUiApiImpl("OSKUI_RequestAPI", a_version, a_outVersion);
}
#else
void* OSFUI_RequestAPI(
	std::uint32_t a_version, std::uint32_t* a_outVersion) noexcept
{
	return RequestUiApiImpl("OSFUI_RequestAPI", a_version, a_outVersion);
}
#endif
