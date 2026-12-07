#include "../../tools/cef_host/FrameSchedule.h"
#include "../../tools/cef_host/RevealState.h"
#include "check.h"

#include <algorithm>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace
{
    using osfui::cefhost::FrameSchedule;
    struct Surface { bool texture{}; };
    struct Rect { int x{}, y{}, width{ 1920 }, height{ 1080 }; };
    struct View
    {
        bool hidden{}, closing{}, loaded{}, popupShown{};
        osfui::cefhost::RevealState reveal;
        Surface surface, popup;
        Rect popupRect;
        std::uint64_t paintSerial{}, publishedPaintSerial{};
        FrameSchedule::Clock::time_point lastPaint{};
        int order{};
        double Scale() const { return 1; }
    };
    struct Layer { Surface* surface; float x, y, width, height; };
    struct CompositionHarness
    {
        FrameSchedule output;
        std::map<std::string, std::unique_ptr<View>> views;
        unsigned width{ 1920 }, height{ 1080 }, viewportWidth{ 1920 }, viewportHeight{ 1080 };
        std::uint64_t epoch{ 1 };
        struct Graphics
        {
            unsigned calls{};
            bool available{ true }, complete{};
            std::vector<Layer> layers;
            bool Publish(std::span<const Layer> input, unsigned, unsigned, std::uint64_t, bool allReady)
            {
                ++calls; complete = allReady; layers.assign(input.begin(), input.end());
                return available;
            }
        } graphics;
        Rect ViewBounds(const View&) const { return {}; }
        bool ScheduleFrame(bool) { return false; }

        // Run the production composition policy with only GPU publication stubbed.
#include "../../tools/cef_host/HostComposition.inl"
    };
    void PaintReady(View& view)
    {
        view.loaded = true;
        view.reveal.Begin(1);
        view.reveal.Sentinel();
        view.reveal.Painted();
        view.surface.texture = true;
        ++view.paintSerial;
    }
    void ScheduleChecks()
    {
        using namespace std::chrono_literals;
        const auto start = FrameSchedule::Clock::time_point{};
        FrameSchedule pacer;
        CHECK(pacer.Remaining(start) == 0ns);
        pacer.Published(start);
        CHECK(pacer.Remaining(start) == FrameSchedule::period);
        CHECK(pacer.Remaining(start + 10ms) == FrameSchedule::period - 10ms);
        CHECK(pacer.Remaining(start + 16ms) == 666667ns);
        FrameSchedule coalesced; // A coalesced publication keeps the 60 Hz deadline.
        coalesced.Published(start);
        coalesced.Published(start + FrameSchedule::period + 4ms);
        CHECK(coalesced.Remaining(start + FrameSchedule::period + 4ms) == FrameSchedule::period - 4ms);

        // Three browsers offering updates every millisecond still share 60 slots.
        FrameSchedule busy;
        int frames = 0;
        for (int ms = 0; ms < 1000; ++ms) for (int view = 0; view < 3; ++view) {
            const auto now = start + std::chrono::milliseconds(ms);
            if (busy.Remaining(now) == 0ns) { ++frames; busy.Published(now); }
        }
        CHECK(frames == 60);

        // Small scheduling lateness does not become a new full-period sleep.
        FrameSchedule delayed;
        delayed.Published(start);
        delayed.Published(start + 19ms);
        CHECK(delayed.Remaining(start + 19ms) == 2 * FrameSchedule::period - 19ms);
        delayed.Published(start + 35ms);
        CHECK(delayed.Remaining(start + 35ms) == 3 * FrameSchedule::period - 35ms);

        // A backpressure/visibility stall does not permit a catch-up burst.
        CHECK(delayed.Remaining(start + 1s) == 0ns);
        delayed.Invalidate();
        CHECK(!delayed.Queue(start + 1s, true));
        delayed.Published(start + 1s);
        CHECK(delayed.Remaining(start + 1s) == FrameSchedule::period);
        CHECK(delayed.Remaining(start + 1010ms) == FrameSchedule::period - 10ms);

        FrameSchedule output;
        CHECK(!output.Queue(start));
        output.Invalidate();
        CHECK(!output.Queue(start, true)); // No deadline yet, so no coalescing window.
        CHECK(output.Queue(start) == 0ns);
        output.Invalidate(); // More paints replace pixels without another wake.
        CHECK(!output.Queue(start));
        CHECK(output.Woke());
        output.Blocked();
        CHECK(output.Pending());
        CHECK(!output.Queue(start));
        CHECK(!output.Woke());
        output.Unblock();
        CHECK(output.Queue(start) == 0ns);
        CHECK(output.Woke());
        output.Published(start);
        CHECK(!output.Pending());
        output.Invalidate();
        CHECK(output.Queue(start + 10ms) == FrameSchedule::period - 10ms);
        CHECK(output.Woke());
        CHECK(output.Queue(start + FrameSchedule::period, true) == 4ms);
        CHECK(output.Woke());
        CHECK(!output.Queue(start + FrameSchedule::period + 4ms, true));
        output.Published(start + FrameSchedule::period + 4ms);
        output.Invalidate();
        CHECK(output.Queue(start + 1s) == 0ns);
        CHECK(output.Woke());
        output.NoViews();
        CHECK(!output.Queue(start + 1s));
        output.Invalidate();
        CHECK(output.Queue(start + 1s) == 0ns);
        output.Stop(); // A posted timer callback cannot resurrect shutdown work.
        CHECK(!output.Woke());
        output.Unblock(); output.Invalidate();
        CHECK(!output.Pending() && !output.Queue(start + 2s));
    }
    void RevealChecks()
    {
        osfui::cefhost::RevealState reveal;
        CHECK(!reveal.Ready() && !reveal.Sentinel());
        reveal.Begin(1);
        reveal.Painted(); // Show paint arrived before the renderer sentinel.
        CHECK(!reveal.Ready());
        CHECK(reveal.Sentinel());
        CHECK(!reveal.Sentinel()); // Duplicate sentinels do not restart the gate.
        CHECK(reveal.NeedsRefresh(1) && !reveal.NeedsRefresh(2));
        reveal.Begin(2); // Resize/show invalidates a queued retry for the old reveal.
        CHECK(!reveal.NeedsRefresh(1));
        CHECK(reveal.Sentinel());
        reveal.Painted();
        CHECK(reveal.Ready() && !reveal.NeedsRefresh(2));
        reveal.Reset(); // Hide, navigation, and renderer loss invalidate the gate.
        CHECK(!reveal.Ready() && !reveal.Sentinel() && !reveal.NeedsRefresh(2));
    }
}

int main()
{
    ScheduleChecks();
    RevealChecks();

    CompositionHarness host;
    auto& view = *host.views.emplace("menu", std::make_unique<View>()).first->second;
    host.output.Invalidate();
    host.Compose(); // Requested, but not loaded: never publish an empty frame.
    CHECK(host.graphics.calls == 0 && host.output.Pending());
    view.loaded = true; view.surface.texture = true;
    view.reveal.Begin(1); view.reveal.Painted();
    host.Compose(); // A paint before the reveal sentinel is not presentable.
    CHECK(host.graphics.calls == 0 && host.output.Pending());
    view.reveal.Sentinel(); host.Compose();
    CHECK(host.graphics.calls == 0 && host.output.Pending());
    view.reveal.Painted(); view.surface.texture = false; host.Compose();
    CHECK(host.graphics.calls == 0 && host.output.Pending());
    PaintReady(view); host.Compose();
    CHECK(host.graphics.calls == 1 && host.graphics.complete && !host.output.Pending());
    CHECK(host.graphics.layers.size() == 1 && host.graphics.layers[0].surface == &view.surface);
    CHECK(view.publishedPaintSerial == view.paintSerial);

    auto& sibling = *host.views.emplace("sibling", std::make_unique<View>()).first->second;
    host.orderDirty = true;
    host.output.Invalidate(); host.Compose();
    CHECK(host.graphics.calls == 2 && !host.graphics.complete); // Healthy view keeps updating.
    CHECK(host.graphics.layers.size() == 1 && host.graphics.layers[0].surface == &view.surface);
    view.hidden = true; host.output.Invalidate(); host.Compose();
    CHECK(host.graphics.calls == 2 && host.output.Pending()); // Hidden old menu cannot fill a new reveal.
    sibling.loaded = true; sibling.reveal.Begin(2); host.Compose();
    CHECK(host.graphics.calls == 2 && host.output.Pending());
    PaintReady(sibling); host.Compose();
    CHECK(host.graphics.calls == 3 && host.graphics.complete);
    CHECK(host.graphics.layers.size() == 1 && host.graphics.layers[0].surface == &sibling.surface);

    sibling.surface.texture = false; sibling.reveal.Reset();
    host.output.Invalidate(); host.Compose(); // Resize/navigation invalidates the old surface.
    CHECK(host.graphics.calls == 3 && host.output.Pending());
    PaintReady(sibling); host.graphics.available = false; host.Compose();
    CHECK(host.graphics.calls == 4 && host.output.Pending());
    CHECK(sibling.publishedPaintSerial != sibling.paintSerial); // Full ring retains pending work.
    host.output.Unblock(); host.graphics.available = true; host.Compose();
    CHECK(host.graphics.calls == 5 && !host.output.Pending());
    CHECK(sibling.publishedPaintSerial == sibling.paintSerial);
    sibling.closing = true; host.output.Invalidate(); host.Compose();
    CHECK(host.graphics.calls == 5 && !host.output.Pending()); // All hidden/closing: no work remains.

    sibling.closing = false; view.hidden = false;
    host.output.Invalidate(); host.Compose();
    CHECK(host.graphics.layers[0].surface == &view.surface); // equal z uses map order
    sibling.order = -1; host.orderDirty = true; host.output.Invalidate(); host.Compose();
    CHECK(host.graphics.layers[0].surface == &sibling.surface);
    host.views.erase("sibling"); host.orderDirty = true; host.output.Invalidate(); host.Compose();
    CHECK(host.graphics.layers.size() == 1 && host.graphics.layers[0].surface == &view.surface);

    std::printf("cef_composition_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
