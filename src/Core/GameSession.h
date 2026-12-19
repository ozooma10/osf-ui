#pragma once

#include <atomic>
#include <cstdint>

namespace OSFUI
{
	// VM/load callbacks can precede the next runtime tick. Stamp incoming
	// work at receipt and hold the next session until that tick retires the old one.
	class GameSession
	{
	public:
		static std::uint64_t Current() { return s_current.load(std::memory_order_acquire); }
		static std::uint64_t Advance() { return s_current.fetch_add(1, std::memory_order_acq_rel) + 1; }
		static void Acknowledge(std::uint64_t a_generation) { s_applied = a_generation; }
		static bool ResetPending() { return s_applied != Current(); }

	private:
		inline static std::atomic_uint64_t s_current{ 1 };
		inline static std::uint64_t s_applied{ 1 }; // runtime tick only
	};
}
