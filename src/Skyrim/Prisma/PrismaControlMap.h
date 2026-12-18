#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace OSFUI::Skyrim
{
	struct PrismaGamepadEvent
	{
		int w3cButtonIndex{ -1 };
		std::uint32_t skyrimIdCode{ 0 };
		std::string action;
		bool down{ false };
	};

	[[nodiscard]] nlohmann::json BuildSkyrimControlMapJson();
	[[nodiscard]] std::optional<PrismaGamepadEvent> MapXInputToPrismaGamepad(std::uint32_t a_xinputCode, bool a_down);
}
