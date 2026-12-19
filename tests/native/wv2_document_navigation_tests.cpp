#include "../../tools/webview2_host/DocumentNavigation.h"
#include "../../tools/webview2_host/ViewSuspension.h"
#include "BrowserPageMessages.h"
#include "Views/ViewRecoveryTracker.h"
#include "check.h"
#include <iostream>

int main()
{
    // A failed Resume leaves a logical show pending. The retry may be a
    // navigation with no further SetHidden, including a deferred wake.
    for (bool deferred : {false, true}) {
        osfui::webview2::ViewSuspension view;
        std::string actions;
        bool resumeOk = false;
        auto wake = [&] {
            view.Wake([&] { actions += 'R'; return resumeOk; },
                [&] { actions += 'S'; return true; },
                [&] { actions += 'D'; }, [&] { actions += 'V'; });
        };
        const auto token = view.Begin();
        if (!deferred) CHECK(!view.Complete(token, true, true));
        view.RequestShow();
        if (deferred) {
            wake();
            CHECK(actions.empty() && view.Complete(token, true, false));
        }
        wake();
        CHECK(actions == "R" && !view.AcceptsInput(false));
        resumeOk = true;
        wake();
        CHECK(actions == "RRSDV" && view.AcceptsInput(false));
        wake();
        CHECK(actions == "RRSDVD");
        const auto again = view.Begin();
        view.RequestShow();
        wake();
        view.Hide();
        CHECK(view.Complete(again, true, true));
        wake();
        CHECK(actions == "RRSDVDRD");
    }

    // Each post wakes the same suspended view. Even continuous failures
    // must allow all three navigation retries to run on schedule.
    {
        osfui::webview2::ViewSuspension view;
        OSFUI::ViewRecoveryTracker recovery;
        const auto token = view.Begin();
        CHECK(!view.Complete(token, true, true));
        view.RequestShow();
        std::uint32_t attempts = 0;
        for (int now = 0; now <= 22; ++now) {
            const int deadline = now <= 2 ? 2 : now <= 7 ? 7 : 22;
            view.Wake([&] {
                const auto failure = recovery.ScheduleFailure("menu", now);
                CHECK(!failure.exhausted && failure.nextAttempt == attempts + 1);
                CHECK(failure.retryDelay == deadline - now);
                return false;
            }, [] { return true; }, [] {}, [] {});
            const auto due = recovery.TakeDue(now);
            if (now != deadline) {
                CHECK(due.empty());
                continue;
            }
            CHECK(due == std::vector<std::string>{"menu"});
            ++attempts;
            CHECK(recovery.BeginAttempt("menu") == attempts);
            const auto retryFailure = recovery.ScheduleFailure("menu", now);
            CHECK(retryFailure.exhausted == (attempts == 3));
        }
        CHECK(attempts == 3 && recovery.TakeDue(100).empty());
        CHECK(recovery.Clear("menu"));
        CHECK(recovery.ScheduleFailure("menu", 100).retryDelay == 2);
    }

    osfui::browser::PendingMessages queued;
    queued.Push("old reply during suspension");
    queued.BeginNavigation();
    queued.Push("superseded");
    queued.BeginNavigation();
    queued.Push("new startup");
    CHECK(queued.Take().empty()); // previous document signaled readiness late
    queued.CommitNavigation();
    CHECK(queued.Take() == std::deque<std::string>{"new startup"});
    queued.Push("old event");
    queued.CommitNavigation(); // page-initiated reload
    CHECK(queued.Empty());

    osfui::webview2::ViewSuspension suspension;
    CHECK(!suspension.AcceptsInput(true));
    const auto show = suspension.Begin();
    CHECK(!suspension.RequestWake()); // Show before completion
    CHECK(!suspension.AcceptsInput(false));
    CHECK(suspension.Complete(show, true, false));
    CHECK(suspension.RequestWake() && !suspension.AcceptsInput(false));
    suspension.Resumed();
    CHECK(suspension.AcceptsInput(false));
    const auto failed = suspension.Begin();
    CHECK(!suspension.RequestWake()); // ProcessFailed while hidden
    CHECK(suspension.Pending() && suspension.Complete(failed, true, true));
    CHECK(suspension.RequestWake());
    suspension.Resumed();
    const auto declined = suspension.Begin();
    CHECK(!suspension.RequestWake()); // DevTools requested during suspension
    CHECK(suspension.Complete(declined, false, true) && suspension.Active());
    CHECK(!suspension.RequestWake()); // No Resume for a declined suspension
    const auto idle = suspension.Begin();
    CHECK(!suspension.Complete(idle, true, true));
    CHECK(!suspension.Active() && suspension.RequestWake());

    osfui::webview2::DocumentNavigation document;
    CHECK(!document.Loaded(true, 404));
    CHECK(!document.Loaded(false, 200));
    CHECK(document.Loaded(true, 200) && document.Loaded(true, -1));
    document.Start(1);
    document.Commit(1, false);
    CHECK(document.DomReady(1));
    document.Complete(true);
    document.Start(2); // Stop before commit retains the previous document and input.
    CHECK(document.Cancel(2, true));
    CHECK(!document.loading && document.usable && document.domReady);
    CHECK(!document.Cancel(2, true)); // Late/duplicate cancellation is inert.
    document.Start(3);
    document.Start(4); // Replaced navigation, including same-URL reloads.
    CHECK(!document.Cancel(3, true));
    CHECK(document.loading);
    CHECK(!document.DomReady(3));
    CHECK(!document.Commit(3, false));
    CHECK(!document.committed);
    CHECK(document.Commit(4, false));
    CHECK(!document.Commit(4, false));
    CHECK(!document.usable && !document.domReady);
    document.Start(4); // A redirect callback with the same ID preserves state.
    CHECK(document.committed);
    CHECK(document.Cancel(4, true)); // Explicitly allow a stopped partial document.
    CHECK(!document.loading && document.usable && document.domReady);
    document.Start(5);
    document.Commit(5, true);
    CHECK(document.Cancel(5, true));
    CHECK(!document.loading && !document.usable && !document.domReady);
    CHECK(!document.DomReady(5)); // Error-page DOM must not admit input after Stop.
    document = {};
    document.Start(6);
    CHECK(document.Cancel(6, true)); // No proven document on the first pre-commit Stop.
    CHECK(!document.loading && !document.usable && !document.domReady);
    document.Start(7);
    document.Commit(7, false);
    CHECK(document.DomReady(7));
    CHECK(document.Cancel(7, false)); // Current source must still pass the origin guard.
    CHECK(!document.usable && !document.domReady);
    document = {}; // Renderer destruction invalidates every ID and document.
    CHECK(!document.Current(7));
    CHECK(!document.Cancel(0, true));
    std::cout << "wv2_document_navigation_tests: " << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures;
}
