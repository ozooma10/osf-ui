#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace OSFUI
{
	struct EngineAdapterLuid
	{
		std::uint32_t low{ 0 };
		std::uint32_t high{ 0 };
	};

	[[nodiscard]] bool IsEngineGraphicsHealthy();
	[[nodiscard]] std::optional<EngineAdapterLuid> QueryEngineAdapterLuid();
	[[nodiscard]] bool PrefersSharedMemoryTransport();
	void RequestSharedMemoryFallback(std::string_view a_reason);
}
