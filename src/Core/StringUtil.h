#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace OSFUI::StringUtil
{
	namespace detail
	{
		[[nodiscard]] constexpr char LowerAsciiChar(char a_c) noexcept
		{
			return (a_c >= 'A' && a_c <= 'Z') ? static_cast<char>(a_c + 32) : a_c;
		}
	}

	struct StringHash
	{
		using is_transparent = void;
		std::size_t operator()(std::string_view value) const noexcept { return std::hash<std::string_view>{}(value); }
	};

	struct FoldedHash
	{
		using is_transparent = void;
		std::size_t operator()(std::string_view value) const noexcept
		{
			std::uint64_t hash = 14695981039346656037ull;
			for (char c : value) {
				hash ^= static_cast<unsigned char>(detail::LowerAsciiChar(c));
				hash *= 1099511628211ull;
			}
			return static_cast<std::size_t>(hash);
		}
	};

	// Owning ASCII lowercase copy; non-A-Z bytes are unchanged.
	[[nodiscard]] inline std::string ToLowerAscii(std::string_view a_s)
	{
		std::string out(a_s);
		for (char& c : out) {
			c = detail::LowerAsciiChar(c);
		}
		return out;
	}

	[[nodiscard]] constexpr bool EqualsCaseInsensitiveAscii(std::string_view a_lhs, std::string_view a_rhs) noexcept
	{
		if (a_lhs.size() != a_rhs.size()) {
			return false;
		}
		for (std::size_t i = 0; i < a_lhs.size(); ++i) {
			if (detail::LowerAsciiChar(a_lhs[i]) != detail::LowerAsciiChar(a_rhs[i])) {
				return false;
			}
		}
		return true;
	}

	struct FoldedEqual
	{
		using is_transparent = void;
		bool operator()(std::string_view left, std::string_view right) const noexcept
		{
			return EqualsCaseInsensitiveAscii(left, right);
		}
	};

	namespace detail
	{
		// A UTF-8 continuation byte is 10xxxxxx. Lead bytes and ASCII are not.
		[[nodiscard]] constexpr bool IsUtf8Continuation(char a_c) noexcept
		{
			return (static_cast<unsigned char>(a_c) & 0xC0) == 0x80;
		}
	}

	[[nodiscard]] inline std::size_t Utf8TruncateLen(std::string_view a_s, std::size_t a_maxBytes) noexcept
	{
		if (a_s.size() <= a_maxBytes) {
			return a_s.size();
		}
		std::size_t n = a_maxBytes;
		while (n > 0 && detail::IsUtf8Continuation(a_s[n])) {
			--n;
		}
		return n;
	}
}
