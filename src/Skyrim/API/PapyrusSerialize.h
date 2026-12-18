#pragma once

#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "API/PapyrusApi.h"
#include "Core/Json.h"

namespace OSFUI::Skyrim::PapyrusCodec
{
	// Serializes positional arguments from JavaScript into a JSON array string for Skyrim Papyrus
	// (Skyrim Papyrus lacks Starfield's Var[] type, so callbacks receive JSON payload strings).
	[[nodiscard]] inline std::string EncodeArgsJson(const std::vector<API::Papyrus::Value>& a_args)
	{
		nlohmann::json arr = nlohmann::json::array();
		for (const auto& arg : a_args) {
			if (std::holds_alternative<std::monostate>(arg)) {
				arr.push_back(nullptr);
			} else if (const auto* b = std::get_if<bool>(&arg)) {
				arr.push_back(*b);
			} else if (const auto* i = std::get_if<std::int32_t>(&arg)) {
				arr.push_back(*i);
			} else if (const auto* f = std::get_if<float>(&arg)) {
				arr.push_back(std::isfinite(*f) ? nlohmann::json(*f) : nlohmann::json(nullptr));
			} else if (const auto* s = std::get_if<std::string>(&arg)) {
				arr.push_back(*s);
			} else if (const auto* form = std::get_if<API::Papyrus::FormValue>(&arg)) {
				arr.push_back(nlohmann::json{ { "formId", form->id } });
			}
		}
		return Json::Dump(arr);
	}

	[[nodiscard]] inline std::optional<std::uint64_t> ParseReplyToken(std::string_view a_token) noexcept
	{
		if (a_token.empty()) return std::nullopt;
		std::uint64_t value = 0;
		const auto* begin = a_token.data();
		const auto* end = begin + a_token.size();
		const auto [ptr, ec] = std::from_chars(begin, end, value);
		if (ec != std::errc{} || ptr != end || value == 0) return std::nullopt;
		return value;
	}

	[[nodiscard]] inline std::optional<nlohmann::json> ParseBoundedJson(std::string_view a_json,
		std::size_t a_maxBytes = 1024u * 1024u)
	{
		if (a_json.empty() || a_json.size() > a_maxBytes) return std::nullopt;
		return Json::Parse(a_json);
	}
}
