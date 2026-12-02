#pragma once
#include <chrono>
#include <optional>

namespace osfui::cefhost
{
    // CEF UI-thread publication state: one output cadence for the entire view
    // stack, not one cadence per browser. Exactly one wake may be queued; a full
    // ring retains dirty work until an acknowledgment or resize unblocks it.
    class FrameSchedule
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr auto period = std::chrono::nanoseconds(16'666'667);
        static constexpr auto coalescingWindow = std::chrono::milliseconds(4);

        void Invalidate() { if (wake_ != Wake::Stopped) dirty_ = true; }
        bool Pending() const { return dirty_; }
        Clock::duration Remaining(Clock::time_point now) const
        {
            return now >= next_ ? Clock::duration::zero() : next_ - now;
        }
        // coalesce: a bounded grace period for a recently animating layer whose
        // next paint has not joined this batch. It does not move the 60 Hz deadline.
        std::optional<Clock::duration> Queue(Clock::time_point now, bool coalesce = false)
        {
            if (!dirty_ || wake_ != Wake::Idle) return std::nullopt;
            if (coalesce && (!started_ || now >= next_ + coalescingWindow)) return std::nullopt;
            wake_ = Wake::Queued;
            return coalesce ? next_ + coalescingWindow - now : Remaining(now);
        }
        bool Woke()
        {
            if (wake_ != Wake::Queued) return false;
            wake_ = Wake::Idle;
            return dirty_;
        }
        void Published(Clock::time_point now)
        {
            dirty_ = false;
            // Advance the deadline rather than sleeping a full period after each
            // copy; a stall never earns a burst of catch-up publications.
            if (!started_ || now >= next_ + period) next_ = now + period;
            else next_ += period;
            started_ = true;
        }
        void NoViews() { dirty_ = false; }
        void Blocked() { wake_ = Wake::Blocked; }
        void Unblock() { if (wake_ == Wake::Blocked) wake_ = Wake::Idle; }
        void Stop() { dirty_ = false; wake_ = Wake::Stopped; }
    private:
        enum class Wake { Idle, Queued, Blocked, Stopped };
        Wake wake_{ Wake::Idle };
        bool dirty_{};
        bool started_{};
        Clock::time_point next_{};
    };
}
