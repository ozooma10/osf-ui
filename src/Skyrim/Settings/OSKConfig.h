#pragma once

#include <string>
#include <string_view>

#include "Core/StringUtil.h"

namespace OSFUI::Skyrim
{
	struct OSKConfig
	{
		bool developerMode{ false };
		std::string language;
		std::string transport{ "auto" };
		bool dxvkVulkanInterop{ true };
		bool prismaCompat{ true };
	};

	namespace detail
	{
		[[nodiscard]] inline std::string_view TrimAscii(std::string_view a_s) noexcept
		{
			while (!a_s.empty() && (a_s.front() == ' ' || a_s.front() == '\t' || a_s.front() == '\r' || a_s.front() == '\n')) {
				a_s.remove_prefix(1);
			}
			while (!a_s.empty() && (a_s.back() == ' ' || a_s.back() == '\t' || a_s.back() == '\r' || a_s.back() == '\n')) {
				a_s.remove_suffix(1);
			}
			return a_s;
		}

		[[nodiscard]] inline bool ParseBoolValue(std::string_view a_value, bool a_default) noexcept
		{
			if (StringUtil::EqualsCaseInsensitiveAscii(a_value, "true") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_value, "1") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_value, "yes") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_value, "on")) {
				return true;
			}
			if (StringUtil::EqualsCaseInsensitiveAscii(a_value, "false") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_value, "0") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_value, "no") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_value, "off")) {
				return false;
			}
			return a_default;
		}
	}

	[[nodiscard]] inline OSKConfig ParseOSKConfigIni(std::string_view a_text)
	{
		OSKConfig cfg{};
		std::string section;

		std::size_t pos = 0;
		while (pos <= a_text.size()) {
			const auto nl = a_text.find('\n', pos);
			const auto rawLine = nl == std::string_view::npos ? a_text.substr(pos) : a_text.substr(pos, nl - pos);
			pos = nl == std::string_view::npos ? a_text.size() + 1 : nl + 1;

			auto line = detail::TrimAscii(rawLine);
			if (line.empty() || line.front() == ';' || line.front() == '#') continue;

			if (line.front() == '[' && line.back() == ']') {
				section = StringUtil::ToLowerAscii(detail::TrimAscii(line.substr(1, line.size() - 2)));
				continue;
			}

			const auto eq = line.find('=');
			if (eq == std::string_view::npos) continue;

			const auto key = detail::TrimAscii(line.substr(0, eq));
			auto val = detail::TrimAscii(line.substr(eq + 1));
			// Strip inline comment outside quoted values.
			if (!val.empty() && val.front() == '"' && val.size() >= 2 && val.back() == '"') {
				val = val.substr(1, val.size() - 2);
			} else {
				if (const auto semi = val.find_first_of(";#"); semi != std::string_view::npos) {
					val = detail::TrimAscii(val.substr(0, semi));
				}
			}

			if (section.empty() || section == "general") {
				if (StringUtil::EqualsCaseInsensitiveAscii(key, "DeveloperMode") ||
					StringUtil::EqualsCaseInsensitiveAscii(key, "bDeveloperMode")) {
					cfg.developerMode = detail::ParseBoolValue(val, cfg.developerMode);
				} else if (StringUtil::EqualsCaseInsensitiveAscii(key, "Language") ||
					StringUtil::EqualsCaseInsensitiveAscii(key, "sLanguage")) {
					cfg.language = std::string(val);
				}
			}
			if (section.empty() || section == "general" || section == "rendering") {
				if (StringUtil::EqualsCaseInsensitiveAscii(key, "Transport") ||
					StringUtil::EqualsCaseInsensitiveAscii(key, "sTransport")) {
					if (!val.empty()) cfg.transport = StringUtil::ToLowerAscii(val);
				} else if (StringUtil::EqualsCaseInsensitiveAscii(key, "DxvkVulkanInterop") ||
					StringUtil::EqualsCaseInsensitiveAscii(key, "bDxvkVulkanInterop")) {
					cfg.dxvkVulkanInterop = detail::ParseBoolValue(val, cfg.dxvkVulkanInterop);
				}
			}
			if (section.empty() || section == "compat") {
				if (StringUtil::EqualsCaseInsensitiveAscii(key, "PrismaCompat") ||
					StringUtil::EqualsCaseInsensitiveAscii(key, "bPrismaCompat")) {
					cfg.prismaCompat = detail::ParseBoolValue(val, cfg.prismaCompat);
				}
			}
		}
		return cfg;
	}
}
