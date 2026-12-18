#include "../../tools/webview2_host/DocumentNavigation.h"
#include "../../tools/webview2_host/ViewSuspension.h"
#include "check.h"
#include <iostream>

int main()
{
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
    document.Commit(3, false);
    CHECK(!document.committed);
    document.Commit(4, false);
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
