#pragma once

#include <atomic>
#include <cstdint>
#include <utility>

namespace OSFUI::Skyrim
{
	class ControlOwnership
	{
	public:
		std::uint32_t Capture(std::uint32_t a_enabled, std::uint32_t a_blocked)
		{
			m_owned = a_enabled & a_blocked;
			return m_owned;
		}
		std::uint32_t Release() { return std::exchange(m_owned, 0u); }

	private:
		std::uint32_t m_owned{};
	};

	// Keep a button press and release on the same path for this capture.
	enum class MouseSource { None, Raw, DirectInput, Legacy };
	class MouseRoute
	{
	public:
		bool Accept(MouseSource a_source) noexcept
		{
			auto expected = m_source.load();
			if (expected != MouseSource::None) return expected == a_source;
			return m_source.compare_exchange_strong(expected, a_source) || expected == a_source;
		}
		void Reset() noexcept { m_source.store(MouseSource::None); }

	private:
		std::atomic<MouseSource> m_source{ MouseSource::None };
	};
}
