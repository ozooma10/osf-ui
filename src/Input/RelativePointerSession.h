#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include "OSFUI.h"

namespace OSFUI
{
	// Runtime owns the session and dispatches native callbacks. WndProc submits input only.
	class RelativePointerSession
	{
	public:
		// Runtime lifecycle.
		bool Begin(std::string_view a_viewId);
		void End(std::string_view a_viewId);
		void Cancel(std::string_view a_viewId = {});
		void ResetSession();
		void ReconcileOwner(std::string_view a_allowedView);
		void Drain();

		// Window thread; never invoke native callbacks.
		bool AccumulateMotion(int a_dx, int a_dy);
		bool AccumulateWheel(int a_wheelDelta);
		void RequestEnd();
		void RequestCancel();

	private:
		enum class Stop { kNone, kEnd, kCancel };
		struct Input
		{
			float dx{}, dy{}, wheel{};
			Stop stop{};
		};
		bool Submit(Input a_input);
		Input TakeInput(bool a_close);
		bool DispatchMotion(const Input& a_input);
		void Finish(API::RelativePointerPhase a_phase);

		std::uint64_t m_nextSession{1}; // runtime-owned
		std::atomic<std::uint64_t> m_activeSession{}; // zero lets uncaptured WndProc input bypass the lock
		std::mutex m_inputMutex; // never held across a callback
		Input m_input;
		std::string m_view;  // runtime-owned
	};
}
