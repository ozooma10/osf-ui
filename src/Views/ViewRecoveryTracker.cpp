#include "Views/ViewRecoveryTracker.h"

#include <algorithm>

namespace OSFUI
{
    bool ViewRecoveryTracker::Clear(std::string_view a_viewId)
    {
        return m_states.erase(std::string(a_viewId)) > 0;
    }

    void ViewRecoveryTracker::ClearAll()
    {
        m_states.clear();
    }

    ViewRecoveryTracker::FailureDecision ViewRecoveryTracker::ScheduleFailure(std::string_view a_viewId, double a_now)
    {
        auto& state = m_states[std::string(a_viewId)];

        FailureDecision decision;

        if(state.attempts >= kMaxAttempts) {
            decision.exhausted = true;
            state.pending = false;
            return decision;
        }

        decision.nextAttempt = state.attempts + 1;
        decision.attemptsRemaining = kMaxAttempts - state.attempts;
        // A suspended view can report another failed Resume on every post.
        // Only an actual retry starts a new backoff interval.
        if(!state.pending) {
            state.pending = true;
            state.retryAt = a_now + kBackoffSeconds[state.attempts];
        }
        decision.retryDelay = (std::max)(0.0, state.retryAt - a_now);

        return decision;
    }

    std::vector<std::string> ViewRecoveryTracker::TakeDue(double a_now)
    {
        std::vector<std::string> due;
        for(auto& [viewId, state] : m_states) {
            if(state.pending && state.retryAt <= a_now) {
                due.push_back(viewId);
                state.pending = false;
            }
        }
        return due;
    }

    std::uint32_t ViewRecoveryTracker::BeginAttempt(std::string_view a_viewId)
    {
        const auto it = m_states.find(std::string(a_viewId));
        if(it == m_states.end()) {
            return 0;
        }

        if(it->second.attempts < kMaxAttempts) {
            ++it->second.attempts;
        }

        return it->second.attempts;
    }
}
