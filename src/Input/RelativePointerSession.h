#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

#include "OSFUI.h"

namespace OSFUI
{
	// Runtime owns the session and dispatches native callbacks; WndProc only uses the atomic producers.
	class RelativePointerSession
	{
	public:
		// Runtime lifecycle.
		bool Begin(std::string_view a_viewId);
		void End(std::string_view a_viewId);
		void Cancel(std::string_view a_viewId = {});
		void ReconcileOwner(std::string_view a_allowedView);
		void Drain();

		// Window thread; never invoke native callbacks.
		bool AccumulateMotion(int a_dx, int a_dy);
		bool AccumulateWheel(int a_wheelDelta);
		void RequestEnd();
		void RequestCancel();

	private:
		enum class Stop : std::uint64_t
		{
			kNone = 0,
			kEnd = 1,
			kCancel = 2,
		};
		static constexpr std::uint64_t kStopMask = 0x3ull;
		static constexpr std::uint64_t kActiveBit = 0x4ull;
		static constexpr std::uint64_t kGenShift = 3;

		static constexpr std::uint64_t PackState(std::uint64_t a_gen, bool a_active, Stop a_stop) noexcept
		{
			return (a_gen << kGenShift) | (a_active ? kActiveBit : 0ull) | static_cast<std::uint64_t>(a_stop);
		}
		static constexpr bool IsActiveState(std::uint64_t a_state) noexcept { return (a_state & kActiveBit) != 0; }
		static constexpr Stop StopOf(std::uint64_t a_state) noexcept { return static_cast<Stop>(a_state & kStopMask); }

		void RequestStop(Stop a_stop);
		void ClearState(bool a_advanceGeneration = false);
		Stop TakeStop();
		void Finish(API::RelativePointerPhase a_phase);

		// Packs (generation << 3) | activeBit | stop so RequestStop can never clobber a newer Begin.
		std::atomic<std::uint64_t> m_state{ 0 };
		std::atomic<float> m_dx{ 0.0f };
		std::atomic<float> m_dy{ 0.0f };
		std::atomic<float> m_wheel{ 0.0f };
		std::string m_view;  // runtime-owned
	};
}
