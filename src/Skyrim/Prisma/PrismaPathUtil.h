#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "Core/StringUtil.h"

namespace OSFUI::Skyrim
{
	// OSKUI is reserved for the Skyrim plugin. "prisma" is a valid mod folder.
	inline constexpr std::string_view kPrismaViewModPrefix = "oskui";
	inline constexpr std::string_view kPrismaViewPrefix = "oskui/prisma-";

	[[nodiscard]] inline std::string PrismaViewIdForHandle(std::uint64_t a_handle)
	{
		return std::string(kPrismaViewPrefix) + std::to_string(a_handle);
	}

	[[nodiscard]] inline std::optional<std::uint64_t> ParsePrismaHandleFromViewId(std::string_view a_viewId) noexcept
	{
		if (!a_viewId.starts_with(kPrismaViewPrefix)) return std::nullopt;
		const auto digits = a_viewId.substr(kPrismaViewPrefix.size());
		if (digits.empty() || digits.front() == '0') return std::nullopt;
		std::uint64_t handle = 0;
		const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), handle);
		if (ec != std::errc{} || ptr != digits.data() + digits.size() || handle == 0) {
			return std::nullopt;
		}
		return handle;
	}

	[[nodiscard]] inline bool IsPrismaViewId(std::string_view a_viewId) noexcept
	{
		return ParsePrismaHandleFromViewId(a_viewId).has_value();
	}

	// Normalizes a Prisma CreateView htmlPath relative to Data/PrismaUI/views/.
	// Rejects remote URLs, drive paths, traversal segments, and empty paths.
	[[nodiscard]] inline std::optional<std::string> NormalizePrismaHtmlPath(std::string_view a_rawPath)
	{
		if (a_rawPath.empty()) return std::nullopt;

		std::string full(a_rawPath);
		std::ranges::replace(full, '\\', '/');

		const auto suffixPos = full.find_first_of("?#");
		std::string path = suffixPos == std::string::npos ? full : full.substr(0, suffixPos);
		const std::string suffix = suffixPos == std::string::npos ? std::string{} : full.substr(suffixPos);

		constexpr std::string_view kFilePrefix = "file:///views/";
		if (path.size() >= kFilePrefix.size() &&
			StringUtil::EqualsCaseInsensitiveAscii(std::string_view(path).substr(0, kFilePrefix.size()), kFilePrefix)) {
			path.erase(0, kFilePrefix.size());
		}

		// Reject any other URI scheme or Windows drive specifier.
		if (path.find("://") != std::string::npos || path.find(':') != std::string::npos) {
			return std::nullopt;
		}

		while (!path.empty() && path.front() == '/') {
			path.erase(path.begin());
		}
		if (path.empty()) return std::nullopt;

		const auto lowered = StringUtil::ToLowerAscii(path);
		if (lowered.find("%2f") != std::string::npos ||
			lowered.find("%5c") != std::string::npos ||
			lowered.find("%2e") != std::string::npos) {
			return std::nullopt;
		}

		// Validate path segments cleanly without escaping the virtual host root.
		std::size_t pos = 0;
		while (pos <= path.size()) {
			const auto slash = path.find('/', pos);
			const auto seg = std::string_view(path).substr(pos, slash == std::string::npos ? std::string_view::npos : slash - pos);
			if (seg == "." || seg == "..") {
				return std::nullopt;
			}
			if (slash == std::string::npos) break;
			pos = slash + 1;
		}

		while (!path.empty() && path.back() == '/') {
			path.pop_back();
		}
		if (path.empty()) return std::nullopt;

		return path + suffix;
	}
}
