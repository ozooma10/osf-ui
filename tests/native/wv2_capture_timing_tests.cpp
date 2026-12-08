#include "CaptureTiming.h"
#include "CaptureVisibility.h"
#include "CompositionPolicy.h"
#include "PublicationCadence.h"
#include "check.h"
#include <cstdio>

namespace
{
	using Cadence = osfui::webview2::PublicationCadence;
	using namespace std::chrono_literals;

	struct Simulation
	{
		Cadence cadence;
		int frames{};
		int pending{};
		int latest{};
		int timerPublishes{};
		int superseded{};
		std::chrono::microseconds timerDelay{};

		void Publish(Cadence::Time now, int serial)
		{
			CHECK(serial > latest);
			latest = serial;
			++frames;
			cadence.Published(now);
			pending = 0;
		}

		void Advance(Cadence::Time now)
		{
			const auto deadline = cadence.WakeAt();
			if (pending && deadline && *deadline + timerDelay <= now) {
				++timerPublishes;
				Publish(*deadline + timerDelay, pending);
			}
		}

		void Capture(Cadence::Time now, int serial)
		{
			Advance(now);
			if (pending) ++superseded;
			if (cadence.Defer(now)) {
				pending = serial;
			} else {
				Publish(now, serial);
			}
		}

		void HideOrResize()
		{
			cadence.Reset();
			pending = 0;
		}
	};

	void CheckPublicationCadence()
	{
		const Cadence::Time start{ 1s };
		for (int hz : { 60, 120, 144, 240 }) {
			Simulation sim;
			for (int i = 0; i < 10 * hz; ++i) {
				const auto offset = std::chrono::nanoseconds{ std::int64_t(i) * 1'000'000'000 / hz };
				sim.Capture(start + offset, i + 1);
			}
			CHECK(sim.frames >= 599 && sim.frames <= 601);
			sim.Advance(start + 11s);
			CHECK(sim.latest == 10 * hz);
			CHECK(sim.frames <= 602);
			CHECK(!sim.cadence.WakeAt());
			if (hz == 60) CHECK(sim.timerPublishes == 0 && sim.superseded == 0);
			if (hz > 60) CHECK(sim.superseded > 0);
		}
		osfui::webview2::CaptureVisibility visibility;
		visibility.AddVisibleView(false);
		visibility.AddVisibleView(true);
		CHECK(visibility.presentedViews == 1 && !visibility.complete);
		visibility.AddVisibleView(false);
		CHECK(visibility.presentedViews == 1);
		visibility.AddVisibleView(true);
		CHECK(visibility.presentedViews == 2);
		visibility.AddVisibleView(true);
		CHECK(visibility.presentedViews == 3);
		Simulation multi;
		multi.cadence.ResetForVisibility(true);
		int serialMulti = 0;
		for (int i = 0; i < 1440; ++i) {
			multi.Capture(start + std::chrono::nanoseconds{ std::int64_t(i) * 1'000'000'000 / 144 }, ++serialMulti);
		}
		CHECK(multi.frames >= 749 && multi.frames <= 751);
		multi.Advance(start + 11s);
		CHECK(multi.latest == serialMulti && !multi.cadence.WakeAt());
		multi.cadence.ResetForVisibility(false);
		const auto multiFrames = multi.frames;
		for (int i = 0; i < 1440; ++i) {
			multi.Capture(start + 12s + std::chrono::nanoseconds{ std::int64_t(i) * 1'000'000'000 / 144 }, ++serialMulti);
		}
		CHECK(multi.frames - multiFrames >= 599 && multi.frames - multiFrames <= 601);
		multi.HideOrResize();
		multi.Advance(start + 25s);
		CHECK(!multi.cadence.WakeAt());
		Simulation mixed;
		mixed.Capture(start, 1);
		mixed.Capture(start + 1ms, 2);
		CHECK(mixed.latest == 2 && !mixed.cadence.WakeAt());
		mixed.Capture(start + 2ms, 3);
		mixed.Capture(start + 3ms, 4);
		CHECK(mixed.cadence.WakeAt() && mixed.pending == 4);
		CHECK(mixed.cadence.WakeAt() == start + Cadence::singleViewPeriod);
		mixed.Advance(start + Cadence::singleViewPeriod - 1ns);
		CHECK(mixed.latest == 2);
		mixed.Advance(start + Cadence::singleViewPeriod);
		CHECK(mixed.latest == 4 && !mixed.cadence.WakeAt());
		mixed.Advance(start + 34ms);
		CHECK(mixed.latest == 4 && !mixed.cadence.WakeAt());
		mixed.Capture(start + 35ms, 5);
		mixed.Capture(start + 36ms, 6);
		mixed.HideOrResize();
		mixed.Advance(start + 10s);
		CHECK(mixed.latest == 5 && !mixed.cadence.WakeAt());
		mixed.Capture(start + 10s, 7);
		CHECK(mixed.latest == 7);
		mixed.Capture(start + 10s + 1ms, 8);
		mixed.Capture(start + 10s + 2ms, 9);
		CHECK(mixed.latest == 8 && mixed.pending == 9);
		mixed.Advance(start + 11s);
		CHECK(mixed.latest == 9 && !mixed.cadence.WakeAt());
		for (int i = 0; i < 30; ++i) mixed.Capture(start + 12s + i * 100ms, i + 10);
		CHECK(mixed.latest == 39 && !mixed.cadence.WakeAt());
		Simulation varying;
		varying.timerDelay = 800us; // The message loop rounds the wait up to a whole millisecond.
		int serial = 0;
		for (int second = 0; int hz : { 144, 60, 30, 144 }) {
			for (int i = 0; i < hz; ++i) {
				const auto offset = std::chrono::nanoseconds{ std::int64_t(i) * 1'000'000'000 / hz };
				varying.Capture(start + std::chrono::seconds(second) + offset, ++serial);
			}
			++second;
		}
		varying.Advance(start + 5s);
		CHECK(varying.latest == serial && varying.frames >= 209 && varying.frames <= 213);
		Cadence ringBlocked;
		ringBlocked.Published(start);
		CHECK(!ringBlocked.Defer(start + 1ms)); // the ring accepts one independent early paint
		ringBlocked.Published(start + 1ms);
		CHECK(ringBlocked.Defer(start + 2ms) && ringBlocked.WakeAt());
		CHECK(!ringBlocked.Defer(start + 33ms)); // ring still full at this attempt
		CHECK(!ringBlocked.WakeAt()); // matching consume ACK or a newer capture will retry
		CHECK(!ringBlocked.Defer(start + 71ms));
		ringBlocked.Published(start + 71ms);
		CHECK(!ringBlocked.Defer(start + 72ms));
		ringBlocked.Published(start + 72ms);
		CHECK(ringBlocked.Defer(start + 73ms)); // a prolonged stall earns only one extra frame
	}

	PROCESS_POWER_THROTTLING_STATE ReadPolicy()
	{
		PROCESS_POWER_THROTTLING_STATE policy{ PROCESS_POWER_THROTTLING_CURRENT_VERSION, 0, 0 };
		CHECK(::GetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &policy, sizeof(policy)));
		return policy;
	}

	void CheckPolicy(const PROCESS_POWER_THROTTLING_STATE& expected)
	{
		const auto actual = ReadPolicy();
		CHECK(actual.ControlMask == expected.ControlMask);
		CHECK(actual.StateMask == expected.StateMask);
	}
}

int main()
{
	CheckPublicationCadence();
	using osfui::webview2::UseNvidia158Composition;
	CHECK(UseNvidia158Composition("158.0.4370.61", 0x10DE));
	CHECK(UseNvidia158Composition("158.0.4370.99", 0x10DE));
	CHECK(!UseNvidia158Composition("158.0.4370.61", 0x1002)); // AMD
	CHECK(!UseNvidia158Composition("158.0.4370.61", 0x8086)); // Intel
	CHECK(!UseNvidia158Composition("158.0.4370.61", 0));
	for (auto version : { "157.0.0.0", "159.0.0.0", "1580.0.0.0", "158.0.0.0 beta",
		"unknown", "", "158.0", "158..0.1", "158.0.0.", "158.0.0.x", "158.0.0.0.1" }) {
		CHECK(!UseNvidia158Composition(version, 0x10DE));
	}
	const auto defaults = osfui::browser::WebViewBrowserArguments();
	CHECK(osfui::webview2::CompositionBrowserArguments(false) == defaults);
	CHECK(osfui::webview2::CompositionBrowserArguments(true) ==
		defaults + L" --enable-features=DelegatedCompositing:mode/limit_to_ui --disable-skia-graphite");
	for (const auto& option : osfui::browser::ChromiumSwitches(osfui::browser::Backend::Cef)) {
		CHECK(option.value.find("DelegatedCompositing") == option.value.npos);
		CHECK(option.name != "disable-skia-graphite");
	}

	// A show request can arrive before the controller or its document exists.
	osfui::webview2::CaptureVisibility waiting;
	waiting.AddVisibleView(false);
	CHECK(waiting.requested && waiting.presentedViews == 0 && !waiting.complete);
	waiting.AddVisibleView(true); // A ready sibling can supply a partial frame.
	CHECK(waiting.presentedViews == 1 && !waiting.complete);
	osfui::webview2::CaptureVisibility revealed;
	revealed.AddVisibleView(true); // A painted page can legitimately be transparent.
	CHECK(revealed.presentedViews == 1 && revealed.complete);

	const auto original = ReadPolicy();
	// Emulate an occluded host's coarse-timer policy in this test process only.
	// Also set an unrelated policy bit to check that it survives both transitions.
	auto throttled = original;
	throttled.ControlMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION | PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
	throttled.StateMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
	throttled.StateMask &= ~PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
	CHECK(::SetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &throttled, sizeof(throttled)));
	auto active = throttled;
	active.StateMask &= ~PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
	{
		osfui::webview2::CaptureTiming timing;
		CHECK(timing.Disable() == ERROR_SUCCESS);
		CheckPolicy(throttled);
		for (int i = 0; i < 3; ++i) {
			const auto result = timing.Enable();
			CHECK(result.timer == TIMERR_NOERROR);
			CHECK(result.policyError == ERROR_SUCCESS);
			CHECK(timing.Enable().policyError == ERROR_SUCCESS);
			CheckPolicy(active);
			CHECK(timing.Disable() == ERROR_SUCCESS);
			CHECK(timing.Disable() == ERROR_SUCCESS);
			CheckPolicy(throttled);
		}
		CHECK(timing.Enable().policyError == ERROR_SUCCESS);
		CheckPolicy(active);
	} // Early host teardown must also restore the original process policy.
	CheckPolicy(throttled);
	auto restore = original;
	CHECK(::SetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &restore, sizeof(restore)));
	{
		osfui::webview2::CaptureTiming timing;
		CHECK(timing.Enable().policyError == ERROR_SUCCESS);
	}
	CheckPolicy(original);
	std::printf("WebView2 rendering: %d checks, %d failures (Ganesh and UI delegation, capture timing and pacing, visibility, teardown)\n",
		g_checks, g_failures);
	return g_failures ? 1 : 0;
}
