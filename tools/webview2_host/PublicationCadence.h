#pragma once

#include <chrono>
#include <optional>

namespace osfui::webview2
{
	// WGC frames arrive on compositor ticks. Gate publication separately so a
	// 144 Hz compositor can supply 60 Hz without rounding to every third tick.
	class PublicationCadence
	{
	public:
		using Clock = std::chrono::steady_clock;
		using Time = Clock::time_point;
		static constexpr auto singleViewPeriod = std::chrono::nanoseconds{ 16'666'667 };
		static constexpr auto multiViewPeriod = std::chrono::nanoseconds{ 13'333'334 };

		bool Defer(Time now)
		{
			// Allow one early independent damage notification. Charging its
			// period against the nominal deadline bounds the extra publication
			// to one, regardless of the native compositor's refresh rate.
			waiting = next && now + period < *next;
			return waiting;
		}

		void Published(Time now)
		{
			// Advance from the nominal deadline. A stall cannot accumulate extra credit.
			if (!next || now >= *next + period) next = now;
			*next += period;
			waiting = false;
		}

		std::optional<Time> WakeAt() const
		{
			if (!waiting) return std::nullopt;
			return *next - period;
		}

		// Independent visible views can damage different pixels between two
		// updates of the same menu. Reserve up to 15 extra publications/s.
		void ResetForVisibility(bool multiplePresented)
		{
			period = multiplePresented ? multiViewPeriod : singleViewPeriod;
			Reset();
		}

		void Reset() { next.reset(); waiting = false; }

	private:
		std::chrono::nanoseconds period{ singleViewPeriod };
		std::optional<Time> next;
		bool waiting{};
	};
}
