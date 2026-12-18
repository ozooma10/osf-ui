#include "OSFUI.h"
#include "API/BridgeApi.h"
#if defined(OSFUI_GAME_SKYRIM)
#	include "Skyrim/Prisma/PrismaCompatService.h"
#endif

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

extern "C" {
#if defined(OSFUI_GAME_SKYRIM)
__declspec(dllexport) void* OSKUI_RequestAPI(
	std::uint32_t a_version, std::uint32_t* a_outVersion) noexcept
{
	return RequestUiApiImpl("OSKUI_RequestAPI", a_version, a_outVersion);
}

__declspec(dllexport) void* OSKUI_RequestPrismaCompatAPI(std::uint8_t a_version) noexcept
{
	return OSFUI::Skyrim::PrismaCompatService::Get().Interface(
		static_cast<PRISMA_UI_API::InterfaceVersion>(a_version));
}

__declspec(dllexport) void OSKUI_PrismaVR_DeliverChar(std::uint32_t a_codePoint) noexcept
{
	OSFUI::Skyrim::PrismaCompatService::Get().EnqueueVrChar(a_codePoint);
}

__declspec(dllexport) void OSKUI_PrismaVR_DeliverVKey(std::uint32_t a_vk, bool a_isDown) noexcept
{
	OSFUI::Skyrim::PrismaCompatService::Get().EnqueueVrVKey(a_vk, a_isDown);
}
#else
__declspec(dllexport) void* OSFUI_RequestAPI(
	std::uint32_t a_version, std::uint32_t* a_outVersion) noexcept
{
	return RequestUiApiImpl("OSFUI_RequestAPI", a_version, a_outVersion);
}
#endif
}
