#pragma once

#include <array>
#include <cstdint>

namespace OSFUI
{
	// Window-thread ownership of a complete key press, across capture changes.
	class KeyOwnership
	{
	public:
		bool Consume(std::uint32_t a_vk, bool a_down, bool a_capture)
		{
			if (a_vk >= m_owners.size()) return a_capture;
			auto& owner = m_owners[a_vk];
			if (a_down) {
				if (owner == Owner::None) {
					owner = a_capture ? Owner::Overlay : Owner::Game;
					if (owner == Owner::Overlay) ++m_overlayOwned;
				}
				return a_capture || owner == Owner::Overlay;
			}
			const bool wasOverlay = owner == Owner::Overlay;
			const bool consume = wasOverlay || (owner == Owner::None && a_capture);
			if (wasOverlay) --m_overlayOwned;
			owner = Owner::None;
			return consume;
		}

		[[nodiscard]] bool HasOverlayOwned() const noexcept { return m_overlayOwned != 0; }

		void ClearGameOwned() noexcept
		{
			for (auto& owner : m_owners) {
				if (owner == Owner::Game) owner = Owner::None;
			}
		}

		void SeedGameHeld(std::uint32_t a_vk) noexcept
		{
			if (a_vk < m_owners.size() && m_owners[a_vk] == Owner::None) {
				m_owners[a_vk] = Owner::Game;
			}
		}

		void Reset() noexcept
		{
			m_owners.fill(Owner::None);
			m_overlayOwned = 0;
		}

	private:
		enum class Owner : std::uint8_t { None, Game, Overlay };
		std::array<Owner, 256> m_owners{};
		std::uint16_t          m_overlayOwned{ 0 };
	};
}
