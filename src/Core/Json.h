#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace OSFUI::Json
{
	using Value = nlohmann::json;

	// Non-throwing JSON serialization.
	[[nodiscard]] inline std::string Dump(const Value& a_value, int a_indent = -1)
	{
		return a_value.dump(a_indent, ' ', /*ensure_ascii=*/false, Value::error_handler_t::replace);
	}

	// Appends a_text as a JSON string literal (with surrounding quotes).
	// Matches Dump(Value(a_text)) byte-for-byte, including U+FFFD replacement on invalid UTF-8.
	inline void AppendEscapedString(std::string& a_out, std::string_view a_text)
	{
		const std::size_t startSize = a_out.size();
		a_out.reserve(startSize + a_text.size() + 2);
		a_out.push_back('"');
		const char* data = a_text.data();
		const std::size_t size = a_text.size();
		std::size_t runStart = 0;
		for (std::size_t i = 0; i < size; ++i) {
			const auto c = static_cast<unsigned char>(data[i]);
			if (c >= 0x20 && c < 0x80 && c != '"' && c != '\\') continue;
			if (c >= 0x80) {
				const auto isCont = [&](std::size_t idx) {
					return idx < size && (static_cast<unsigned char>(data[idx]) & 0xC0) == 0x80;
				};
				bool valid = false;
				std::size_t extra = 0;
				if (c >= 0xC2 && c <= 0xDF && isCont(i + 1)) {
					valid = true;
					extra = 1;
				} else if (c >= 0xE0 && c <= 0xEF && isCont(i + 1) && isCont(i + 2)) {
					const auto c1 = static_cast<unsigned char>(data[i + 1]);
					valid = !((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 >= 0xA0));
					extra = 2;
				} else if (c >= 0xF0 && c <= 0xF4 && isCont(i + 1) && isCont(i + 2) && isCont(i + 3)) {
					const auto c1 = static_cast<unsigned char>(data[i + 1]);
					valid = !((c == 0xF0 && c1 < 0x90) || (c == 0xF4 && c1 >= 0x90));
					extra = 3;
				}
				if (valid) {
					i += extra;
					continue;
				}
				a_out.resize(startSize);
				a_out.append(Dump(Value(std::string(a_text))));
				return;
			}
			if (i > runStart) a_out.append(data + runStart, i - runStart);
			switch (c) {
			case '"':  a_out.append("\\\""); break;
			case '\\': a_out.append("\\\\"); break;
			case '\b': a_out.append("\\b"); break;
			case '\f': a_out.append("\\f"); break;
			case '\n': a_out.append("\\n"); break;
			case '\r': a_out.append("\\r"); break;
			case '\t': a_out.append("\\t"); break;
			default: {
				static constexpr char kHex[] = "0123456789abcdef";
				const char esc[6]{ '\\', 'u', '0', '0', kHex[c >> 4], kHex[c & 0x0F] };
				a_out.append(esc, sizeof(esc));
				break;
			}
			}
			runStart = i + 1;
		}
		if (size > runStart) a_out.append(data + runStart, size - runStart);
		a_out.push_back('"');
	}

	// Parses text (comments allowed); std::nullopt on malformed input.
	[[nodiscard]] inline std::optional<Value> Parse(std::string_view a_text)
	{
		Value parsed = Value::parse(a_text, /*cb=*/nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true);
		if (parsed.is_discarded()) { return std::nullopt; }
		return parsed;
	}

	// std::nullopt on a missing file or bad JSON.
	[[nodiscard]] std::optional<Value> ParseFile(const std::filesystem::path& a_path, std::string* a_outError = nullptr);

	// Returns a_default for missing or wrong-typed fields without throwing.
	template <class T> requires std::is_arithmetic_v<std::decay_t<T>> || std::is_convertible_v<std::decay_t<T>, std::string_view>
	[[nodiscard]] auto Get(const Value& a_obj, std::string_view a_key, T&& a_default)
	{
		using D = std::decay_t<T>;
		using R = std::conditional_t<std::is_convertible_v<D, std::string_view>, std::string, D>;

		const auto fallback = [&] { return R(std::forward<T>(a_default)); };

		const auto it = a_obj.find(a_key);
		if (it == a_obj.end()) {
			return fallback();
		}
		if constexpr (std::is_same_v<R, std::string>) {
			return it->is_string() ? it->get<std::string>() : fallback();
		} else if constexpr (std::is_same_v<D, bool>) {
			return it->is_boolean() ? it->get<bool>() : fallback();
		} else if constexpr (std::is_floating_point_v<D>) {
			return it->is_number() ? static_cast<R>(it->get<double>()) : fallback();
		} else {
			if (!it->is_number_integer()) {
				return fallback();
			}
			if (it->is_number_unsigned()) {
				const auto value = it->get<std::uint64_t>();
				return std::in_range<R>(value) ? static_cast<R>(value) : fallback();
			}
			const auto value = it->get<std::int64_t>();
			return std::in_range<R>(value) ? static_cast<R>(value) : fallback();
		}
	}

	[[nodiscard]] inline const Value* GetArray(const Value& a_obj, std::string_view a_key)
	{
		const auto it = a_obj.find(a_key);
		return it != a_obj.end() && it->is_array() ? &*it : nullptr;
	}

	[[nodiscard]] inline const Value* GetObject(const Value& a_obj, std::string_view a_key)
	{
		const auto it = a_obj.find(a_key);
		return it != a_obj.end() && it->is_object() ? &*it : nullptr;
	}

	void ReportUnknownKeys(const Value& a_obj, std::initializer_list<std::string_view> a_known, std::string_view a_sourceName, bool a_warn);
}
