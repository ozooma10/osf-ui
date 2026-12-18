#pragma once

#if defined(OSFUI_GAME_SKYRIM)
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include "RE/Skyrim.h"
#	include "SKSE/SKSE.h"
#	ifdef min
#		undef min
#	endif
#	ifdef max
#		undef max
#	endif
#else
#	include "RE/Starfield.h"
#	include "SFSE/SFSE.h"
#endif

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined(OSFUI_GAME_SKYRIM)
#	ifdef ERROR
#		undef ERROR
#	endif
namespace REX
{
#	define OSKUI_MAKE_REX_LOGGER(NAME, LEVEL)                                         \
		template <class... Args>                                                       \
		struct [[maybe_unused]] NAME                                                   \
		{                                                                              \
			explicit NAME(                                                             \
				spdlog::format_string_t<Args...> a_fmt,                                \
				Args&&... a_args,                                                      \
				std::source_location a_loc = std::source_location::current())          \
			{                                                                          \
				spdlog::log(                                                           \
					spdlog::source_loc{                                                \
						a_loc.file_name(),                                             \
						static_cast<int>(a_loc.line()),                                \
						a_loc.function_name() },                                       \
					spdlog::level::LEVEL,                                              \
					a_fmt,                                                             \
					std::forward<Args>(a_args)...);                                    \
			}                                                                          \
		};                                                                             \
		template <class... Args>                                                       \
		NAME(spdlog::format_string_t<Args...>, Args&&...) -> NAME<Args...>;

	OSKUI_MAKE_REX_LOGGER(TRACE, trace)
	OSKUI_MAKE_REX_LOGGER(DEBUG, debug)
	OSKUI_MAKE_REX_LOGGER(INFO, info)
	OSKUI_MAKE_REX_LOGGER(WARN, warn)
	OSKUI_MAKE_REX_LOGGER(ERROR, err)

#	undef OSKUI_MAKE_REX_LOGGER
}
#endif
