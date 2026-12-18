#pragma once

#include <cstdint>

namespace osfui::webview2
{
	// A wake invalidates the intent to suspend. Only TrySuspend's completion
	// knows whether the controller actually needs Resume.
	class ViewSuspension
	{
	public:
		enum class State { Active, Suspending, Suspended };

		bool Active() const { return m_state == State::Active; }
		bool AcceptsInput(bool a_hidden) const { return !a_hidden && Active(); }
		bool Pending() const { return m_state == State::Suspending; }

		std::uint64_t Begin()
		{
			m_state = State::Suspending;
			return ++m_token;
		}

		bool RequestWake()
		{
			++m_token;
			return m_state == State::Suspended;
		}

		// True when the caller must resume or drain deferred work.
		bool Complete(std::uint64_t a_token, bool a_success, bool a_hidden)
		{
			m_state = a_success ? State::Suspended : State::Active;
			return m_token != a_token || !a_hidden;
		}

		void Resumed() { m_state = State::Active; }

	private:
		State m_state{ State::Active };
		std::uint64_t m_token{};
	};
}
