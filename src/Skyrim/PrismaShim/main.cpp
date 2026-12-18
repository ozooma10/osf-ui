#include <SKSE/SKSE.h>

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>

#include <cstdint>

namespace
{
	using RequestCompatFn = void* (*)(std::uint8_t) noexcept;
	using DeliverCharFn = void (*)(std::uint32_t) noexcept;
	using DeliverVKeyFn = void (*)(std::uint32_t, bool) noexcept;

	HMODULE OskUiModule() noexcept
	{
		return ::GetModuleHandleW(L"OSKUI.dll");
	}
}

extern "C" {
__declspec(dllexport) void* RequestPluginAPI(std::uint8_t a_version) noexcept
{
	const auto mod = OskUiModule();
	if (!mod) {
		SKSE::log::error("PrismaUI shim: OSKUI.dll is not loaded; cannot supply RequestPluginAPI");
		return nullptr;
	}
	const auto fn = reinterpret_cast<RequestCompatFn>(::GetProcAddress(mod, "OSKUI_RequestPrismaCompatAPI"));
	if (!fn) {
		SKSE::log::error("PrismaUI shim: OSKUI_RequestPrismaCompatAPI export missing in OSKUI.dll");
		return nullptr;
	}
	return fn(a_version);
}

__declspec(dllexport) void PrismaVR_DeliverChar(std::uint32_t a_codePoint) noexcept
{
	if (const auto mod = OskUiModule()) {
		if (const auto fn = reinterpret_cast<DeliverCharFn>(::GetProcAddress(mod, "OSKUI_PrismaVR_DeliverChar"))) {
			fn(a_codePoint);
		}
	}
}

__declspec(dllexport) void PrismaVR_DeliverVKey(std::uint32_t a_vk, bool a_isDown) noexcept
{
	if (const auto mod = OskUiModule()) {
		if (const auto fn = reinterpret_cast<DeliverVKeyFn>(::GetProcAddress(mod, "OSKUI_PrismaVR_DeliverVKey"))) {
			fn(a_vk, a_isDown);
		}
	}
}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse, {
		.log = true,
		.logLevel = spdlog::level::info,
		.logName = "PrismaUI_Shim",
		.logPattern = "[%m-%d %T.%e] [%L] %v",
		.logRotate = 1,
		.trampoline = false,
	});

	if (!OskUiModule()) {
		SKSE::log::warn("PrismaUI shim: OSKUI.dll not yet loaded during SKSEPluginLoad (expected if load order differs; RequestPluginAPI will resolve at kPostLoad/kDataLoaded)");
	} else {
		SKSE::log::info("PrismaUI 1.5.1 drop-in shim ready (forwarding to OSKUI.dll)");
	}
	return true;
}
