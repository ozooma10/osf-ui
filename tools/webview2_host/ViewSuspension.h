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
		bool AcceptsInput(bool a_hidden) const { return !a_hidden && Active() && !m_showPending; }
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

		// A failed or deferred Resume must retain the show intent until a
		// later wake, including a recovery navigation, restores visibility.
		void RequestShow() { m_showPending = true; }
		void Hide() { m_showPending = false; }

		void Wake(auto a_resume, auto a_show, auto a_drain, auto a_reveal)
		{
			if (RequestWake()) {
				if (!a_resume()) return;
				Resumed();
			}
			if (Pending()) return;
			const bool showing = m_showPending;
			if (showing) {
				if (!a_show()) return;
				m_showPending = false;
			}
			a_drain();
			if (showing) a_reveal();
		}

	private:
		bool m_showPending{};
		State m_state{ State::Active };
		std::uint64_t m_token{};
	};
}
