#pragma once

#include "BrowserProtocol.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace osfui::browser
{
	// Which shared ring slots a host may overwrite. A published slot stays reserved until the
	// game acknowledges its serial, i.e. every GPU read of it has finished. Serials never
	// restart, so a late acknowledgement for a replaced ring cannot free a slot of the new one.
	class TextureRingSlots
	{
	public:
		// Round-robin from the slot after the last publish. nullopt is normal backpressure.
		[[nodiscard]] std::optional<std::uint32_t> Acquire() const
		{
			for (std::uint32_t offset = 0; offset < kRingSlots; ++offset) {
				const auto slot = (m_next + offset) % kRingSlots;
				if (!m_published[slot] || m_acknowledged[slot] >= m_published[slot]) return slot;
			}
			return std::nullopt;
		}

		// Consumed even when the fence signal then fails; that failure ends the host.
		[[nodiscard]] std::uint64_t NextSerial() { return ++m_serial; }

		void Published(std::uint32_t a_slot, std::uint64_t a_serial)
		{
			m_published[a_slot] = a_serial;
			m_latest = a_slot;
			m_next = (a_slot + 1) % kRingSlots;
		}

		// False for a slot outside the ring. A serial that was never issued is ignored.
		bool Acknowledge(std::uint32_t a_slot, std::uint64_t a_serial)
		{
			if (a_slot >= kRingSlots) return false;
			if (a_serial <= m_serial) m_acknowledged[a_slot] = (std::max)(m_acknowledged[a_slot], a_serial);
			return true;
		}

		// A new ring starts empty and writes slot 0 first; serials keep counting.
		void Reset()
		{
			m_published = {};
			m_acknowledged = {};
			m_next = 0;
		}

		[[nodiscard]] std::uint64_t Serial() const { return m_serial; }

		// The most recently published slot, while it still holds a frame of the current ring.
		[[nodiscard]] std::optional<std::uint32_t> Latest() const
		{
			return m_published[m_latest] ? std::optional<std::uint32_t>(m_latest) : std::nullopt;
		}

	private:
		std::array<std::uint64_t, kRingSlots> m_published{};
		std::array<std::uint64_t, kRingSlots> m_acknowledged{};
		std::uint64_t m_serial{ 0 };
		std::uint32_t m_next{ 0 };
		std::uint32_t m_latest{ 0 };
	};
}
