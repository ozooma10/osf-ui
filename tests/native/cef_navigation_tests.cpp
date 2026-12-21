#include "../../tools/cef_host/LoadState.h"
#include "BrowserPageMessages.h"
#include "check.h"
#include <iostream>

int main()
{
    osfui::browser::PendingMessages pending;
    const auto first = pending.BeginSession(2);
    const auto second = pending.BeginSession(3);
    CHECK(pending.ConsumeSessionAck(first) && pending.Session(3) == 0);
    CHECK(!pending.ConsumeSessionAck("ordinary command"));
    pending.Push(second);
    for (std::size_t i = 0; i < pending.maxCount; ++i) pending.Push("state");
    const auto queued = pending.Take();
    CHECK(queued.size() == pending.maxCount && queued.front() == second);
    CHECK(pending.Session(3) == 0);
    CHECK(pending.ConsumeSessionAck(second) && pending.Session(3) == 3);
    pending.Push("previous reply");
    pending.BeginNavigation();
    CHECK(pending.Session(3) == 0);
    pending.BeginSession(4);
    CHECK(pending.Session(4) == 0);
    pending.Push("before OnLoadStart");
    CHECK(pending.AwaitingCommit() && pending.Take().empty());
    pending.CommitNavigation();
    CHECK(pending.Session(4) == 4);
    CHECK(pending.Take() == std::deque<std::string>{"before OnLoadStart"});
    pending.Push("failed document");
    pending.Discard();
    CHECK(pending.Empty());
    pending.Push("before reload");
    pending.CommitNavigation();
    CHECK(pending.Empty());
    CHECK(osfui::cefhost::DescribeLoadError(-105, "") == "CEF navigation failed (error -105)");
    CHECK(osfui::cefhost::DescribeLoadError(-105, "Name not resolved") == "Name not resolved");
    osfui::cefhost::LoadState state;
    CHECK(!state.End("main", true));
    state.Start("main");
    state.Fail("main");
    CHECK(!state.End("main", true)); // Connection error followed by allowed HTTP URL.
    CHECK(!state.End("main", false)); // Preserve the original error, including its code.
    state.Start("main"); // A genuine commit recovers, even when frame/URL are reused.
    CHECK(state.End("main", true) == true); // Includes completed remote HTTP error pages.
    CHECK(!state.End("main", true)); // Duplicate completion cannot publish success again.
    state.Start("old-frame");
    state.Start("replacement-frame");
    CHECK(!state.End("old-frame", true));
    CHECK(state.End("replacement-frame", true) == true);
    state.Fail("main"); // Pre-commit error has no OnLoadStart or matching OnLoadEnd.
    CHECK(!state.End("main", true));
    state.Start("main");
    CHECK(state.End("main", false) == false); // Origin/status rejection still reports failure.
    state.Start("main");
    CHECK(state.End("main", true) == true);
    std::cout << "cef_navigation_tests: " << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures;
}
