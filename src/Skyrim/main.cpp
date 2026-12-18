#include "Core/Plugin.h"
#include "Core/Version.h"

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse, {
		.log = true,
		.logLevel = spdlog::level::info,
		.logName = OSFUI::kPluginName,
		.logPattern = "[%m-%d %T.%e] [%=5t] [%L] %v",
		.logRotate = 1,
		.trampoline = true,
		.trampolineSize = 256,
	});

	return OSFUI::Plugin::OnLoad();
}
