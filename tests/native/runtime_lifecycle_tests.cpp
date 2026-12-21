#include "Runtime/Runtime.h"
#include "RuntimeDoubles.h"
#include "Core/GameSession.h"
#include "Render/BrowserNotifications.h"
#include "BrowserMessages.h"
#include "check.h"

#include <latch>
#include <thread>

using namespace OSFUI;
using namespace RuntimeTest;
namespace RuntimeTest {
    extern std::atomic_bool surfaceGpuIdle, surfaceGpuReady;
    extern std::function<void()> beforeSurfaceCopy, afterSurfaceIdleCheck;
}
extern "C" void* OSFUI_RequestSurfaces(std::uint32_t, std::uint32_t*) noexcept;

namespace
{
    struct FixtureFiles
    {
        FixtureFiles()
        {
            const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
            env.dataDir = std::filesystem::temp_directory_path() / ("osfui-lifecycle-" + std::to_string(suffix));
            if (!std::filesystem::create_directory(env.dataDir)) throw std::runtime_error("fixture directory already exists");
            Write("acme/menu", R"({"manifestVersion":1,"kind":"menu"})");
            Write("acme/second", R"({"manifestVersion":1,"kind":"menu"})");
            Write("acme/hud", R"({"manifestVersion":1,"kind":"hud","openOnStart":true})");
            Write("other/panel", R"({"manifestVersion":1,"kind":"menu"})");
            Write("osfui/settings", R"({"manifestVersion":1})");
            Write("osfui/keybinds", R"({"manifestVersion":1})");
        }
        ~FixtureFiles()
        {
            std::error_code ec;
            std::filesystem::remove_all(env.dataDir, ec); // Owns the exclusively created temporary directory.
        }
        static void Write(std::string_view view, std::string_view json)
        {
            const auto directory = env.dataDir / "views" / view;
            std::filesystem::create_directories(directory);
            std::ofstream(directory / "manifest.json") << json;
        }
    };

    bool expectedCef = false;

    Runtime& runtime() { return Runtime::Get(); }
    API::BridgeApi& api() { return API::BridgeApi::Get(); }
    std::vector<std::pair<std::string, API::ViewLifecyclePhase>> lifecycle;
    std::vector<API::RelativePointerPhase> pointer;

    void OnLifecycle(const char* view, API::ViewLifecyclePhase phase, void*) noexcept
    {
        lifecycle.emplace_back(view, phase);
        if (phase == API::ViewLifecyclePhase::kShown) {
            CHECK(runtime().IsInputCaptured());
            CHECK(env.paused && env.controlsBlocked && env.cursorFree);
            CHECK(!env.settings.blocks.empty());
        } else if (phase == API::ViewLifecyclePhase::kHidden && !runtime().IsInputCaptured()) {
            // Observers must see settled engine policy when the last menu closes.
            CHECK(!env.paused && !env.controlsBlocked && !env.cursorFree && !env.browserFocus);
        }
    }
    void OnPointer(const char*, API::RelativePointerPhase phase, float, float, float, void*) noexcept
    {
        pointer.push_back(phase);
    }

    void ConcurrentPointerPackets()
    {
        struct Received { int count{}; bool wholePackets{true}; } received;
        const auto observe = [](const char*, API::RelativePointerPhase phase, float dx, float dy, float, void* context) noexcept {
            if (phase != API::RelativePointerPhase::kUpdate) return;
            auto& result = *static_cast<Received*>(context);
            result.wholePackets &= dx == -dy;
            result.count += static_cast<int>(dx);
        };
        CHECK(api().RegisterRelativePointer("packets/first", observe, &received));
        CHECK(api().RegisterRelativePointer("packets/second", observe, &received));
        RelativePointerSession session;
        CHECK(session.Begin("packets/first"));
        std::atomic_bool finished{};
        std::latch firstPacket(1);
        int accepted = 0;
        std::thread window([&] {
            accepted += session.AccumulateMotion(1, -1);
            firstPacket.count_down();
            for (int i = 1; i < 50000; ++i) {
                if (session.AccumulateMotion(1, -1)) ++accepted;
            }
            session.RequestEnd();
            finished.store(true);
        });
        firstPacket.wait();
        for (int frame = 0; !finished.load(); ++frame) {
            session.Drain();
            if (frame % 16 == 0) session.Begin(frame % 32 == 0 ? "packets/second" : "packets/first");
        }
        window.join();
        session.Drain();
        session.Cancel();
        CHECK(accepted > 0 && received.count == accepted);
        CHECK(received.wholePackets);
        CHECK(!session.AccumulateMotion(1, -1));
        api().UnregisterRelativePointer("packets/first");
        api().UnregisterRelativePointer("packets/second");
    }

    int CountLifecycle(std::string_view view, API::ViewLifecyclePhase phase)
    {
        return static_cast<int>(std::ranges::count_if(lifecycle, [&](const auto& item) {
            return item.first == view && item.second == phase;
        }));
    }

    std::optional<nlohmann::json> StateFor(std::string_view view, std::string_view key)
    {
        std::optional<nlohmann::json> value;
        for (const auto& message : env.sent) {
            const auto& body = message.body;
            if (message.view == view && body.value("kind", "") == "state" && body.value("key", "") == key) {
                value = body.at("value");
            }
        }
        return value;
    }

    void CheckReleased()
    {
        CHECK(!runtime().IsInputCaptured());
        CHECK(!env.browserFocus && !env.controlsBlocked && !env.paused && !env.cursorFree);
        CHECK(env.settings.blocks.empty());
    }

    void PluginLoad()
    {
        CHECK(runtime().Initialize());
        CHECK(env.settings.reads == 0);
        CHECK(env.rendererInitializations == 0 && env.compositorCreations == 0);
        CHECK(env.papyrusInstalls == 0 && env.inputHookInstallations == 0);
        CHECK(api().RegisterView("acme/menu")); // Catalog exists before peers are acquired.
        CHECK(!api().RegisterView("osfui/settings"));
        CHECK(!api().RegisterView("OSFUI/KEYBINDS"));
        CHECK(!api().RequestMenu("osfui/settings", true));
        CHECK(!api().RequestMenu("osfui/keybinds", true));
        CHECK(api().RegisterViewLifecycle("acme/menu", &OnLifecycle, nullptr));
        CHECK(api().RegisterViewLifecycle("acme/second", &OnLifecycle, nullptr));
        CHECK(api().RegisterRelativePointer("acme/menu", &OnPointer, nullptr));
        CHECK(!runtime().OnGameWindowKeyboard({ .vk = 0x79, .down = true })); // F10 before capture is untouched.
        CHECK(!runtime().OnGameWindowKeyboard({ .vk = 0x7A, .down = true })); // F11 also requires capture.
    }

    void PostLoad()
    {
        runtime().OnPostLoad();
        CHECK(env.rendererInitializations == 1 && env.compositorCreations == 1);
        CHECK(env.rendererUsesCef == expectedCef);
        CHECK(env.navigations.empty()); // Preparing services does not navigate/start a host.
        CHECK(env.papyrusInstalls == 0 && env.inputHookInstallations == 0);
    }

    void DataReady()
    {
        runtime().OnPostPostDataLoad();
        CHECK(env.papyrusInstalls == 0 && env.inputHookInstallations == 0);
        runtime().Update();
        CHECK(env.filePreparations == 1 && env.papyrusInstalls == 1);
        CHECK(env.menuEventInstalls == 1 && env.focusRegistrations == 1 && env.inputHookInstallations == 1);
        runtime().Update();
        CHECK(env.papyrusInstalls == 1 && env.inputHookInstallations == 1); // Pending work consumed once.
    }

    void LoadHud()
    {
        CHECK(std::ranges::count(env.navigations, "acme/hud") == 1);
        CHECK(env.hidden.at("acme/hud")); // Autostart waits for its own load response.
        QueueLoad("acme/hud");
        QueueHello("acme/hud");
        runtime().Update();
        CHECK(!env.hidden.at("acme/hud"));
        CheckReleased();
    }

    void OpenMenu(std::string_view view = "acme/menu")
    {
        const auto shownBefore = CountLifecycle(view, API::ViewLifecyclePhase::kShown);
        const bool capturedBefore = runtime().IsInputCaptured();
        env.preparedFrameReady = false;
        runtime().EnqueueOpenView(std::string(view));
        runtime().Update();
        QueueLoad(std::string(view));
        QueueHello(std::string(view));
        runtime().Update();
        CHECK(CountLifecycle(view, API::ViewLifecyclePhase::kShown) == shownBefore);
        CHECK(runtime().IsInputCaptured() == capturedBefore);
        env.preparedFrameReady = true;
        runtime().Update();
        CHECK(runtime().IsInputCaptured());
        CHECK(env.inputTarget == view && !env.hidden.at(std::string(view)));
        CHECK(env.paused && env.controlsBlocked && env.cursorFree);
        CHECK(env.settings.blocks.size() == 1);
        CHECK(CountLifecycle(view, API::ViewLifecyclePhase::kShown) == shownBefore + 1);
    }

    void SessionIsolation()
    {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        env.revealFrameReady = true;
        runtime().EnqueueOpenView("acme/menu");
        runtime().Update(); // HUD greeted, menu still waiting for hello
        CHECK(env.hidden.contains("acme/menu"));

        int calls = 0, canceled = 0;
        CHECK(api().RegisterRequest("acme.change", [](const API::Request& request, void* context) noexcept {
            ++*static_cast<int*>(context);
            request.Reply("42");
        }, &calls));
        env.papyrus.states.push_back({ "acme", "sessionForm", { { "formId", 42 } } });
        env.papyrus.events.push_back({ "acme", "itemadded", nlohmann::json::array({ 42 }) });
        CHECK(api().SetState("acme", "native", "123"));
        CHECK(api().EmitEvent("acme/menu", "native-event", "{}"));
        runtime().Update();
        CHECK(StateFor("acme/hud", "sessionForm").has_value());
        const auto tagged = [](std::string_view view, std::string_view key) {
            return std::ranges::any_of(env.sent, [&](const auto& s) {
                return s.view == view && s.body.value("key", "") == key && s.body.value("sessionScoped", false);
            });
        };
        CHECK(tagged("acme/hud", "sessionForm") && !tagged("acme/hud", "native"));

        // Hold one request in the host pipe until after the load, another in the game queue.
        namespace msg = osfui::browser::msg;
        BrowserNotifications pending;
        auto read = [&](const std::string& wire) {
            auto web = msg::FromJson<msg::WebMessage>(*OSFUI::Json::Parse(wire));
            CHECK(pending.Push(BrowserNotification::FromWeb(std::move(web))));
        };
        read(msg::EncodeWebMessage("acme/hud", R"({"kind":"request","name":"change","id":"queued","payload":{}})", GameSession::Current()));
        const auto delayed = msg::EncodeWebMessage("acme/hud", R"({"kind":"request","name":"change","id":"delayed","payload":{}})", GameSession::Current());
        env.sent.clear();
        env.papyrus.resetGeneration = GameSession::Advance();
        read(delayed);
        read(msg::EncodeWebMessage("acme/hud", R"({"kind":"request","name":"change","id":"fresh","payload":{}})", GameSession::Current()));
        env.notifications.push_back([&] {
            for (const auto& item : pending.TakeBatch()) {
                item.DispatchWeb(env.message, [&](const auto&, const auto& json) {
                    const auto error = OSFUI::Json::Parse(json);
                    CHECK(error && error->at("id") != "fresh" && error->at("payload").at("code") == "game-load");
                    ++canceled;
                });
            }
        });
        env.papyrus.events.push_back({ "acme", "current", nlohmann::json::array({ 84 }) });
        env.papyrus.states.push_back({ "acme", "newForm", 84 });
        runtime().Update();
        CHECK(calls == 1 && canceled == 2);
        const auto reset = std::ranges::find_if(env.sent, [](const auto& s) {
            return s.view == "acme/hud" && s.body.value("kind", "") == "sessionReset";
        });
        const auto fresh = std::ranges::find_if(env.sent, [](const auto& s) {
            return s.view == "acme/hud" && s.body.value("key", "") == "newForm";
        });
        CHECK(reset < fresh && fresh != env.sent.end());

        QueueLoad("acme/menu");
        QueueHello("acme/menu");
        runtime().Update();
        CHECK(!StateFor("acme/menu", "sessionForm") && StateFor("acme/menu", "native") == 123);
        CHECK(tagged("acme/menu", "newForm"));
        std::vector<std::string> events;
        for (const auto& s : env.sent) {
            if (s.view == "acme/menu" && s.body.value("kind", "") == "event") events.push_back(s.body.at("name"));
        }
        CHECK(events == std::vector<std::string>({ "native-event", "acme.current" }));
    }

    void RetryExhaustion()
    {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        env.revealFrameReady = true;
        OpenMenu();
        runtime().EnqueueCloseView("acme/menu");
        runtime().Update();
        CHECK(env.hidden.at("acme/menu"));
        auto fail = [] {
            env.notifications.push_back([] {
                env.load({ .viewId = "acme/menu", .failed = true, .description = "Resume failed" });
            });
        };
        auto count = [] { return std::ranges::count(env.navigations, "acme/menu"); };
        auto now = std::chrono::steady_clock::now();
        for (int seconds : { 2, 5, 15 }) {
            const auto previous = count();
            fail();
            runtime().Update(now);
            now += std::chrono::seconds(seconds);
            runtime().Update(now);
            CHECK(count() == previous + 1);
        }
        const auto previous = count();
        fail();
        fail(); // already in the same batch when the first failure tears down the view
        runtime().Update(now);
        CHECK(!env.hidden.contains("acme/menu"));
        runtime().Update(now + std::chrono::seconds(3));
        CHECK(count() == previous && !env.hidden.contains("acme/menu"));
        CheckReleased();
    }

    void NormalLifecycle()
    {
        PluginLoad();
        CHECK(api().SetState("acme", "native", R"({"revision":1})"));
        CHECK(api().SetState("acme", "native", R"({"revision":2})"));
        env.papyrus.states.push_back({ "acme", "script", { { "formId", 42 } } });
        PostLoad();
        // A menu can load before engine readiness, but cannot capture input yet.
        runtime().EnqueueOpenView("acme/menu");
        runtime().Update();
        QueueLoad("acme/menu");
        QueueHello("acme/menu");
        runtime().Update();
        CheckReleased();
        CHECK(env.inputTarget.empty());
        CHECK(StateFor("acme/menu", "native") == nlohmann::json({ { "revision", 2 } }));
        CHECK(StateFor("acme/menu", "script") == nlohmann::json({ { "formId", 42 } }));
        DataReady();
        LoadHud();
        CHECK(StateFor("acme/hud", "native") == nlohmann::json({ { "revision", 2 } }));

        OpenMenu();
        CHECK(!env.browserFocus); // Showing the sentinel is only a queued engine request.
        CHECK(env.focusOpenRequests == 1);
        env.engineFocus = true;
        runtime().Update();
        CHECK(env.browserFocus);
        CHECK(runtime().OnGameWindowKeyboard({ .vk = 0x79, .down = true }));
        CHECK(env.keys == std::vector<std::uint32_t>{ 0x79 }); // F10 is ordinary page input.
        const auto performanceMessages = [] {
            return std::ranges::count_if(env.sent, [](const auto& message) {
                return message.view == "acme/menu" && message.body.value("name", "") == "osfui.debug.performance";
            });
        };
        const auto beforePerformance = performanceMessages();
        CHECK(runtime().OnGameWindowKeyboard({ .vk = 0x7A, .down = true }));
        CHECK(runtime().OnGameWindowKeyboard({ .vk = 0x7A, .down = true, .repeat = true }));
        CHECK(runtime().OnGameWindowKeyboard({ .vk = 0x7A, .down = false }));
        runtime().Update();
        const bool developer = env.settings.values["developerMode"];
        CHECK(performanceMessages() == beforePerformance + (developer ? 1 : 0));
        CHECK(std::ranges::count(env.keys, 0x7A) == (developer ? 0 : 3));
        runtime().Update();
        CHECK(performanceMessages() == beforePerformance + (developer ? 1 : 0));
        CHECK(CountLifecycle("acme/menu", API::ViewLifecyclePhase::kShown) == 1);

        // Alt-Tab loss arrives, but another window hook swallows the focus-gain message.
        env.gameWindowActive = false;
        runtime().OnGameWindowActivation(false);
        runtime().Update();
        CHECK(!env.rendererWindowActive);
        CHECK(runtime().IsVisible() && runtime().IsInputCaptured() && env.controlsBlocked);
        env.gameWindowActive = true;
        runtime().EnqueuePresentationRequest(ViewPresentationRequest::Back);
        runtime().Update();
        CHECK(env.rendererWindowActive);
        CHECK(env.backWindowActive == std::vector<bool>{ true }); // Repair before routing Escape.
        CHECK(env.browserFocus && runtime().IsInputCaptured() && env.controlsBlocked);

        // Foreground sampling also revokes browser input when no loss message arrives.
        env.gameWindowActive = false;
        runtime().Update();
        CHECK(!env.rendererWindowActive);
        env.gameWindowActive = true;
        runtime().Update();
        CHECK(env.rendererWindowActive);

        OpenMenu("acme/second");
        CHECK(CountLifecycle("acme/menu", API::ViewLifecyclePhase::kHidden) == 1);
        CHECK(env.settings.acquisitions == 1); // Menu switch retains a single suppression lease.
        runtime().EnqueueCloseView("acme/second");
        runtime().Update();
        CheckReleased();
        CHECK(env.focusCloseRequests == 1);
        CHECK(CountLifecycle("acme/second", API::ViewLifecyclePhase::kHidden) == 1);
        runtime().Update();
        CHECK(env.settings.releases == 1);
        CHECK(CountLifecycle("acme/second", API::ViewLifecyclePhase::kHidden) == 1);

        // Retire only the requests admitted before the session reset, even if the
        // old callback has already queued a reply when the new tick starts.
        API::Request oldRequest{};
        CHECK(api().RegisterRequest("acme.beforeLoad", [](const API::Request& request, void* context) noexcept {
            *static_cast<API::Request*>(context) = request;
        }, &oldRequest));
        int calls = 0;
        CHECK(api().RegisterRequest("acme.afterLoad", [](const API::Request& request, void* context) noexcept {
            ++*static_cast<int*>(context);
            request.Reply("42");
        }, &calls));
        runtime().Update();
        env.hosts.at(env.viewHosts.at("acme/hud")).message("acme/hud",
            R"({"kind":"request","name":"beforeLoad","id":"old-request","payload":{}})");
        CHECK(oldRequest.m_token);
        oldRequest.Reply("1");
        env.sent.clear();
        env.notifications.push_back([] {
            env.hosts.at(env.viewHosts.at("acme/hud")).message("acme/hud",
                R"({"kind":"request","name":"afterLoad","id":"new-request","payload":{}})");
        });
        // Game load drops session-scoped state, preserves native state, and keeps mod ownership.
        env.papyrus.resetGeneration = GameSession::Advance();
        env.papyrus.states.push_back({ "acme", "new-script", 7 });
        runtime().Update();
        runtime().Update();
        CHECK(calls == 1 && !GameSession::ResetPending());
        int oldReplies = 0, newReplies = 0;
        bool resetSent = false;
        for (const auto& message : env.sent) {
            if (message.view == "acme/hud" && message.body.value("kind", "") == "sessionReset") resetSent = true;
            if (message.body.value("id", "") == "old-request") {
                CHECK(resetSent);
                ++oldReplies;
                CHECK(message.body.at("kind") == "error" && message.body.at("payload").at("code") == "game-load");
            } else if (message.body.value("id", "") == "new-request") {
                ++newReplies;
                CHECK(message.body.at("kind") == "reply" && message.body.at("payload") == 42);
            }
        }
        CHECK(oldReplies == 1 && newReplies == 1);
        env.sent.clear();
        QueueHello("acme/menu");
        runtime().Update();
        CHECK(!StateFor("acme/menu", "script"));
        CHECK(StateFor("acme/menu", "native") == nlohmann::json({ { "revision", 2 } }));
        CHECK(StateFor("acme/menu", "new-script") == 7);
        runtime().EnqueueOpenView("other/panel");
        runtime().Update();
        QueueHello("other/panel");
        runtime().Update();
        CHECK(!StateFor("other/panel", "native") && !StateFor("other/panel", "new-script"));
        runtime().EnqueueCloseView("other/panel");
        runtime().Update();

        env.transition = true;
        runtime().Update();
        CHECK(!runtime().IsVisible() && env.hidden.at("acme/hud"));
        CheckReleased();
        env.transition = false;
        runtime().Update();
        CHECK(!env.hidden.at("acme/hud"));
        runtime().EnqueueCloseView("acme/hud");
        runtime().Update();
        env.transition = true;
        runtime().Update();
        env.transition = false;
        runtime().Update();
        CHECK(!runtime().IsVisible() && env.hidden.at("acme/hud")); // Explicit close survives suspension.
    }

    void LoadDuringDrain()
    {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        env.sent.clear();
        env.papyrus.events.push_back({ "acme", "useform", nlohmann::json::array({ 42 }) });
        env.papyrus.states.push_back({ "acme", "form", 42 });
        // The batch has already been taken by the time browser work runs.
        env.notifications.push_back([] {
            env.papyrus.resetGeneration = GameSession::Advance();
            env.papyrus.states.push_back({ "acme", "fresh", 84 });
        });
        runtime().Update();
        CHECK(GameSession::ResetPending());
        runtime().Update();
        CHECK(!GameSession::ResetPending());
        CHECK(StateFor("acme/hud", "fresh") == 84);
        CHECK(!StateFor("acme/hud", "form"));
        for (const auto& sent : env.sent) CHECK(sent.body.value("name", "") != "acme.useform");
    }

    void ResetDuringSettlement()
    {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        API::Request held{};
        CHECK(api().RegisterRequest("acme.lookup", [](const API::Request& request, void* context) noexcept {
            *static_cast<API::Request*>(context) = request;
        }, &held));
        runtime().Update();
        const auto ask = [&](const char* id) {
            held = {};
            env.message("acme/hud", nlohmann::json{
                { "kind", "request" }, { "name", "lookup" }, { "id", id }, { "payload", nlohmann::json::object() }
            }.dump());
            CHECK(held.m_token);
            return held;
        };
        const auto success = ask("success");
        const auto failure = ask("failure");
        (void)ask("expired");
        env.sent.clear();
        env.notifications.push_back([&] {
            env.papyrus.resetGeneration = GameSession::Advance();
            success.Reply(R"({"formId":42})");
            failure.Reject("old-error");
        });
        // The second native callback pump and the deadline check both run
        // before the runtime can apply the new session on the next tick.
        const auto now = std::chrono::steady_clock::now() + std::chrono::seconds(31);
        runtime().Update(now);
        CHECK(GameSession::ResetPending());
        for (const auto& item : env.sent) CHECK(!item.body.contains("id"));
        runtime().Update(now);
        success.Reply("123");
        runtime().Update(now);
        bool reset = false;
        std::vector<std::string> canceled;
        for (const auto& item : env.sent) {
            if (item.view != "acme/hud") continue;
            if (item.body.value("kind", "") == "sessionReset") reset = true;
            if (!item.body.contains("id")) continue;
            CHECK(reset && item.body.at("kind") == "error" && item.body.at("payload").at("code") == "game-load");
            canceled.push_back(item.body.at("id").get<std::string>());
        }
        std::ranges::sort(canceled);
        CHECK((canceled == std::vector<std::string>{ "expired", "failure", "success" }));
    }

    void ResetActiveInput()
    {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        env.revealFrameReady = true;
        OpenMenu();
        env.message("acme/menu", R"({"kind":"send","name":"osfui.relativePointer","payload":{"active":true}})");
        runtime().Update();
        CHECK((pointer == std::vector{ API::RelativePointerPhase::kBegin }));
        CHECK(runtime().OnGameWindowMouseRelative(12, 4));

        // These requests are stale by the next tick. No transition was sampled.
        env.message("acme/menu", R"({"kind":"send","name":"osfui.relativePointer","payload":{"active":false}})");
        CHECK(api().RequestMenu("acme/menu", false));
        env.papyrus.resetGeneration = GameSession::Advance();
        runtime().Update();
        CheckReleased();
        CHECK(!runtime().OnGameWindowMouseRelative(1, 1));
        runtime().Update();
        CHECK((pointer == std::vector{ API::RelativePointerPhase::kBegin, API::RelativePointerPhase::kCancel }));
        CHECK(env.hidden.at("acme/menu") && !env.hidden.at("acme/hud"));
        CHECK(CountLifecycle("acme/menu", API::ViewLifecyclePhase::kHidden) == 1);

        // Even without a close request the active owner expires. A request
        // made after the load can reopen that same view as a new owner.
        CHECK(api().RequestMenu("acme/menu", true));
        runtime().Update();
        CHECK(runtime().IsInputCaptured());
        env.papyrus.resetGeneration = GameSession::Advance();
        CHECK(api().RequestMenu("acme/menu", true));
        runtime().Update();
        CHECK(CountLifecycle("acme/menu", API::ViewLifecyclePhase::kHidden) == 2);
        CHECK(CountLifecycle("acme/menu", API::ViewLifecyclePhase::kShown) == 3);
        CHECK(runtime().IsInputCaptured() && env.paused);
    }

    void MenuSession()
    {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        env.revealFrameReady = true;
        env.preparedFrameReady = false;
        CHECK(api().RequestMenu("acme/menu", true));
        env.papyrus.resetGeneration = GameSession::Advance();
        runtime().Update();
        CHECK(!env.hidden.contains("acme/menu"));

        env.message("acme/hud", R"({"kind":"request","id":"old","name":"menu.open","payload":{"view":"acme/menu"}})");
        runtime().Update();
        CHECK(env.hidden.contains("acme/menu") && !runtime().IsInputCaptured());
        env.papyrus.resetGeneration = GameSession::Advance();
        runtime().Update();
        QueueLoad("acme/menu");
        QueueHello("acme/menu");
        runtime().Update();
        env.preparedFrameReady = true;
        runtime().Update();
        CheckReleased();

        // A new request made after the load but before the reset tick survives.
        env.papyrus.resetGeneration = GameSession::Advance();
        CHECK(api().RequestMenu("acme/menu", true));
        runtime().Update();
        runtime().Update();
        CHECK(env.paused && runtime().IsInputCaptured());
    }

    void HudMenuReopen()
    {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        OpenMenu();
        runtime().EnqueueCloseView("acme/menu");
        runtime().EnqueueCloseView("acme/hud");
        runtime().Update();
        CheckReleased();
        CHECK(!runtime().IsVisible() && !env.compositorVisible);
        CHECK(env.pointerInput);

        // A consumer reopens its HUD and menu in the same frame after completion.
        // The HUD becomes logically visible while the menu is still preparing.
        env.preparedFrameReady = false;
        runtime().EnqueueOpenView("acme/hud");
        runtime().EnqueueOpenView("acme/menu");
        runtime().Update();
        CHECK(runtime().IsVisible() && !runtime().IsInputCaptured());
        CHECK(!env.compositorVisible && !env.pointerInput);
        env.preparedFrameReady = true;
        runtime().Update();
        CHECK(runtime().IsInputCaptured() && env.inputTarget == "acme/menu");
        // The doubles have no presentable frame. A prepared-menu commit must not
        // bypass the reveal gate and strand pointer input in its disabled state.
        CHECK(!env.compositorVisible && !env.pointerInput);
        env.revealFrameReady = true;
        runtime().Update();
        CHECK(env.compositorVisible && env.pointerInput);
        runtime().EnqueueCloseView("acme/menu");
        runtime().EnqueueCloseView("acme/hud");
        runtime().Update();
        CheckReleased();
        CHECK(!env.compositorVisible && env.pointerInput);
    }

    void StartupFailure(std::string_view scenario)
    {
        PluginLoad();
        if (scenario == "missing-settings") env.settings.ready = false;
        else env.rendererInitializes = false;
        runtime().OnPostLoad();
        CHECK(env.compositorCreations == 0 && env.navigations.empty());
        CHECK(env.diagnostics.Has(scenario == "missing-settings" ? "dependency" : "startup.renderer"));
        runtime().EnqueueOpenView("acme/menu");
        runtime().OnPostPostDataLoad();
        runtime().Update();
        CheckReleased();
        CHECK(env.navigations.empty());
        if (scenario == "missing-settings") {
            CHECK(env.rendererInitializations == 0 && env.inputHookInstallations == 0);
        } else {
            CHECK(env.rendererInitializations == 1);
        }
    }

    void InputFailure(std::string_view scenario)
    {
        PluginLoad();
        PostLoad();
        if (scenario == "input-hook-failure") env.inputHookInstalls = false;
        if (scenario == "focus-menu-failure") env.focusMenuRegisters = false;
        if (scenario == "menu-events-failure") env.menuEventsInstall = false;
        DataReady();
        CHECK(env.diagnostics.Has("startup.input"));
        runtime().EnqueueOpenView("acme/menu");
        runtime().Update();
        CheckReleased();
        CHECK(std::ranges::count(env.navigations, "acme/menu") == 0);
        CHECK(env.inputTarget.empty());
        CHECK(env.diagnostics.Has("view.acme/menu"));
    }

    void SuppressionFailure()
    {
        PluginLoad();
        PostLoad();
        DataReady();
        env.settings.acquireStatus = OSFSettings::API::Status::InternalError;
        runtime().EnqueueOpenView("acme/menu");
        runtime().Update();
        QueueLoad("acme/menu");
        runtime().Update();
        env.preparedFrameReady = true;
        runtime().Update();
        CheckReleased();
        CHECK(env.inputTarget.empty());
        CHECK(CountLifecycle("acme/menu", API::ViewLifecyclePhase::kShown) == 0);
        CHECK(env.diagnostics.Has("input.hotkey-block"));

        env.settings.acquireStatus = OSFSettings::API::Status::Ok;
        OpenMenu();
        env.settings.releaseStatus = OSFSettings::API::Status::InternalError;
        runtime().EnqueueCloseView("acme/menu");
        runtime().Update();
        CHECK(!runtime().IsInputCaptured());
        CHECK(!env.paused && !env.cursorFree && !env.controlsBlocked);
        CHECK(env.settings.blocks.size() == 1); // Failed lease release remains owned and retryable.
        const auto releases = env.settings.releases;
        env.settings.releaseStatus = OSFSettings::API::Status::Ok;
        runtime().Update();
        CheckReleased();
        CHECK(env.settings.releases == releases + 1);
    }

    void Recovery(bool healthyDevice)
    {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        CHECK(api().SetState("acme", "native", "42"));
        OpenMenu();
        env.engineFocus = true;
        runtime().Update();
        runtime().EnqueueRelativePointerCapture("acme/menu", true);
        runtime().Update();
        CHECK(pointer == std::vector<API::RelativePointerPhase>{ API::RelativePointerPhase::kBegin });
        CHECK(runtime().OnGameWindowMouseRelative(4, 5));

        // Model an already displayed GPU frame at the compositor boundary. Failure
        // must explicitly hide it; a default-false double would make this check vacuous.
        env.compositorVisible = true;

        QueueFailure("capture-ring", 0x887A0005u);
        QueueFailure("host-connection"); // Duplicate transport death must not double-release.
        runtime().Update();
        CheckReleased();
        CHECK(!runtime().IsVisible() && !env.compositorVisible);
        CHECK(env.hidden.at("acme/menu") && env.hidden.at("acme/hud"));
        CHECK(!api().IsReady());
        // The final accumulated motion is delivered before the one cancellation edge.
        CHECK((pointer == std::vector<API::RelativePointerPhase>{ API::RelativePointerPhase::kBegin,
            API::RelativePointerPhase::kUpdate, API::RelativePointerPhase::kCancel }));
        CHECK(!runtime().OnGameWindowMouseRelative(1, 1));
        CHECK(CountLifecycle("acme/menu", API::ViewLifecyclePhase::kHidden) == 1);
        CHECK(env.settings.releases == 1 && env.restarts == 0);

        env.gameDeviceHealthy = healthyDevice;
        // Runtime uses the real steady clock. Only wait for its first 1s recovery delay;
        // exact backoff/budget edges are covered with synthetic time in browser_host_recovery_tests.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (env.deviceReleases == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            runtime().Update();
        }
        CHECK(env.deviceReleases == 1 && env.queueReleases == 1);
        if (!healthyDevice) {
            CHECK(env.restarts == 0 && !api().IsReady());
            CHECK(env.diagnostics.Get("runtime.renderer").nextSteps.find("Restart Starfield") != std::string::npos);
            CheckReleased();
            return;
        }
        CHECK(env.restarts == 1);
        env.restartPending[""] = true;
        runtime().Update();
        CHECK(env.restarts == 1 && !api().IsReady() && !runtime().IsVisible());
        env.restartPending[""] = false;
        CHECK(std::ranges::count(env.navigations, "acme/menu") == 2);
        CHECK(std::ranges::count(env.navigations, "acme/hud") == 2);
        CHECK(env.hidden.at("acme/hud") && env.hidden.at("acme/menu"));
        env.sent.clear();
        // A replacement document can request native data before NavigationCompleted.
        // Repeated unavailable frames must preserve its bounded deferred reply.
        CHECK(api().RegisterRequest("acme.recoveryEcho", [](const API::Request& request, void*) noexcept {
            request.Reply(R"({"recovered":true})");
        }, nullptr));
        QueueHello("acme/hud");
        env.notifications.push_back([] {
            env.hosts.at(env.viewHosts.at("acme/hud")).message("acme/hud",
                R"({"kind":"request","name":"recoveryEcho","id":"early-recovery","payload":{}})");
        });
        runtime().Update();
        runtime().Update();
        CHECK(!api().IsReady());
        QueueLoad("acme/hud");
        QueueHello("acme/hud");
        QueueLoad("acme/menu");
        QueueHello("acme/menu");
        runtime().Update();
        runtime().Update(); // Admission observes health on the following lifecycle pass.
        CHECK(api().IsReady());
        CHECK(std::ranges::any_of(env.sent, [](const auto& message) {
            return message.body.value("id", "") == "early-recovery" &&
                message.body.value("kind", "") == "reply" && message.body.at("payload").at("recovered") == true;
        }));
        CHECK(!env.diagnostics.Has("runtime.renderer"));
        CHECK(!env.hidden.at("acme/hud") && env.hidden.at("acme/menu"));
        CHECK(StateFor("acme/menu", "native") == 42 && StateFor("acme/hud", "native") == 42);
        CHECK(CountLifecycle("acme/menu", API::ViewLifecyclePhase::kShown) == 1); // Menus never reopen on recovery.
        CheckReleased();
    }
}

void SurfaceLifecycle()
{
    FixtureFiles::Write("acme/screen", R"({"manifestVersion":1,"kind":"world","texture":"textures/osfui/feeds/test.dds","width":1280,"height":720})");
    PluginLoad(); PostLoad();
    auto& service = runtime().Surfaces();
    const auto initial = env.rendererInitializations;
    CHECK(!service.IsInstantiated("acme/screen"));
    CHECK(service.Acquire("acme/menu") == 0);
    std::uint32_t actual=99;
    CHECK(OSFUI_RequestSurfaces(0x00020000,&actual) == nullptr && actual == 0);
    CHECK(OSFUI_RequestSurfaces(API::Surfaces::kVersion,&actual) == &service && actual == API::Surfaces::kVersion);
    CHECK(OSFUI_RequestSurfaces(0x00010000,&actual) == &service);
    CHECK(OSFUI_RequestSurfaces(0x00010001,&actual) == nullptr && actual == 0); // newer minor than core
    const auto first=service.Acquire("acme/screen"), second=service.Acquire("ACME/SCREEN");
    CHECK(first && second && first!=second);
    service.Update(true);
    CHECK(env.rendererInitializations == initial+1);
    CHECK(service.IsInstantiated("acme/screen"));
    QueueLoad("acme/screen"); service.Update(true);
    std::vector<API::Surfaces::Phase> phases;
    const auto callback=+[](std::uint64_t,API::Surfaces::Phase phase,const char*,void* context) noexcept {
        static_cast<std::vector<API::Surfaces::Phase>*>(context)->push_back(phase);
    };
    auto token=service.BeginInteraction(first,{},callback,&phases);
    CHECK(token);
    CHECK(!service.BeginInteraction(second,{},callback,&phases)); // one pending/active request; callers queue
    surfaceGpuReady=false;
    service.UpdateInteraction(true,true,true,[]{return false;});
    CHECK(phases.empty() && !service.InputRenderer());
    surfaceGpuReady=true;
    service.UpdateInteraction(true,false,true,[]{return false;});
    service.UpdateInteraction(true,true,true,[]{return false;});
    CHECK(phases.empty());
    service.UpdateInteraction(true,true,true,[]{return false;});
    CHECK((phases == std::vector{API::Surfaces::Phase::Rejected}));
    phases.clear();
    token=service.BeginInteraction(first,{},callback,&phases);
    auto admit=[] { env.settings.blocks.insert(777); return true; };
    service.UpdateInteraction(true,true,true,admit); service.UpdateInteraction(true,true,true,admit);
    CHECK((phases == std::vector{API::Surfaces::Phase::Started}));
    CHECK(service.InputView() == "acme/screen");
    service.Release(first); service.UpdateInteraction(true,true,true,admit);
    CHECK((phases == std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    CHECK(!service.InputRenderer());
    service.Update(true);
    CHECK(service.IsInstantiated("acme/screen")); // second lease keeps its browser
    CHECK(env.rendererInitializations == initial+1);
    phases.clear();
    token=service.BeginInteraction(second,{},callback,&phases);
    CHECK(service.EndInteraction(token));
    service.UpdateInteraction(true,true,true,admit);
    CHECK((phases == std::vector{API::Surfaces::Phase::Rejected}));
    phases.clear();
    CHECK(service.BeginInteraction(second,{},callback,&phases));
    service.CancelInteraction(); // cancels the pending request before its first tick
    CHECK(!service.BeginInteraction(second,{},callback,&phases)); // still occupied until the tick applies it
    service.UpdateInteraction(true,true,true,admit);
    CHECK(service.BeginInteraction(second,{},callback,&phases)); // later requests survive the cancel
    service.UpdateInteraction(true,true,true,admit); service.UpdateInteraction(true,true,true,admit);
    CHECK((phases == std::vector{API::Surfaces::Phase::Rejected,API::Surfaces::Phase::Started}));
    service.CancelInteraction(); service.UpdateInteraction(true,true,true,admit);
    CHECK(phases.back() == API::Surfaces::Phase::Ended);
    phases.clear();
    token=service.BeginInteraction(second,{},callback,&phases);
    service.UpdateInteraction(true,true,true,admit); service.UpdateInteraction(true,true,true,admit);
    CHECK(!service.BeginInteraction(second,{},callback,&phases)); // busy: rejected, never queued in core
    CHECK(service.EndInteraction(token));
    service.UpdateInteraction(true,true,true,admit);
    CHECK(!service.EndInteraction(token)); // ended tokens are stale
    CHECK(service.BeginInteraction(second,{},callback,&phases));
    service.UpdateInteraction(true,true,true,admit); service.UpdateInteraction(true,true,true,admit);
    CHECK((phases == std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended,API::Surfaces::Phase::Started}));
    // A transient input owner may outlive service detachment. Retirement must
    // explicitly stop the host before dropping its own strong reference.
    auto retainedHost=service.InputRenderer();
    CHECK(retainedHost);
    const auto shutdowns=env.rendererShutdowns.load(), destructions=env.rendererDestructions.load();
    service.CancelInteraction(); service.UpdateInteraction(true,true,true,admit);
    CHECK(phases.back() == API::Surfaces::Phase::Ended);
    // Interleave the release and runtime tick after the render caller has entered
    // CopyFrame but before its first GPU submission becomes visible to Idle().
    beforeSurfaceCopy=[&] {
        service.Release(second);
        service.Update(true);
        CHECK(service.IsInstantiated("acme/screen"));
        surfaceGpuIdle=false;
    };
    service.CopyFrame(second,nullptr,1,nullptr);
    beforeSurfaceCopy={};
    service.Update(true);
    CHECK(service.IsInstantiated("acme/screen")); // GPU reads retain the host
    afterSurfaceIdleCheck=[&] {
        const auto transient=service.Acquire("acme/screen");
        CHECK(transient);
        service.CopyFrame(transient,nullptr,2,nullptr);
        surfaceGpuIdle=false;
        service.Release(transient);
    };
    surfaceGpuIdle=true; service.Update(true);
    afterSurfaceIdleCheck={};
    CHECK(service.IsInstantiated("acme/screen")); // an entire lease outlived the idle snapshot
    surfaceGpuIdle=true; service.Update(true);
    CHECK(!service.IsInstantiated("acme/screen"));
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    while (env.rendererShutdowns.load()==shutdowns && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(env.rendererShutdowns.load()==shutdowns+1 && env.rendererDestructions.load()==destructions);
    retainedHost.reset();
    deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    while (env.rendererDestructions.load()==destructions && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(env.rendererDestructions.load()==destructions+1 && env.rendererShutdowns.load()==shutdowns+1);
    service.Release(second); // stale releases are harmless
}

void SurfaceReloadLifecycle()
{
    FixtureFiles::Write("worldonly/screen", R"({"manifestVersion":1,"kind":"world","texture":"textures/osfui/feeds/worldonly.dds"})");
    FixtureFiles::Write("acme/screen", R"({"manifestVersion":1,"kind":"world","texture":"textures/osfui/feeds/acme.dds"})");
    env.settings.values["developerMode"] = true;
    PluginLoad(); PostLoad(); DataReady(); LoadHud();
    auto& service = runtime().Surfaces();
    const auto world = service.Acquire("worldonly/screen"), mixed = service.Acquire("acme/screen");
    runtime().Update();
    QueueLoad("worldonly/screen"); QueueHello("worldonly/screen");
    QueueLoad("acme/screen"); QueueHello("acme/screen"); runtime().Update();
    CHECK(std::ranges::find(env.reloadMods,"worldonly") != env.reloadMods.end());
    CHECK(std::ranges::find(env.reloadMods,"acme") != env.reloadMods.end());
    CHECK(env.refreshMod);
    // Refresh the separate loose-file mirrors before announcing completion.
    env.refreshUnchangedOnInitial = true;
    CHECK(env.refreshMod("worldonly", true) == DevViewFiles::RefreshResult::Unchanged);
    env.refreshedMods.clear();
    CHECK(env.refreshMod("worldonly", false) == DevViewFiles::RefreshResult::Refreshed);
    CHECK((env.refreshedMods == std::vector<std::pair<std::string,std::string>>{
        {"","worldonly"},{"surface-worldonly!screen","worldonly"}}));
    env.refreshFailsHost = "surface-worldonly!screen";
    CHECK(env.refreshMod("worldonly", false) == DevViewFiles::RefreshResult::Failed);
    env.refreshFailsHost.clear();
    env.refreshUnchangedOnInitial = false;
    CHECK(std::ranges::count(env.navigations,"worldonly/screen") == 1);
    std::vector<API::Surfaces::Phase> phases;
    const auto callback=+[](std::uint64_t,API::Surfaces::Phase phase,const char*,void* context) noexcept {
        static_cast<std::vector<API::Surfaces::Phase>*>(context)->push_back(phase);
    };
    CHECK(service.BeginInteraction(world,{},callback,&phases));
    runtime().Update(); runtime().Update();
    CHECK(runtime().IsInputCaptured());
    CHECK(runtime().OnGameWindowKeyboard({ .vk = 0x7A, .down = true }));
    runtime().Update();
    CHECK(std::ranges::any_of(env.sent, [](const auto& message) {
        return message.view == "worldonly/screen" && message.body.value("name", "") == "osfui.debug.performance";
    }));
    env.message("worldonly/screen",R"({"kind":"send","name":"osfui.gamepadMode","payload":{"mode":"raw"}})");
    env.reloadCompleted = {"worldonly"}; runtime().Update();
    CheckReleased();
    CHECK((phases == std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    CHECK(std::ranges::count(env.navigations,"worldonly/screen") == 2);
    CHECK(std::ranges::count(env.navigations,"acme/screen") == 1);
    CHECK(std::ranges::count(env.navigations,"acme/hud") == 1);
    CHECK(env.viewHosts.at("worldonly/screen") == "surface-worldonly!screen");
    CHECK(service.LoadState("worldonly/screen") == std::string_view("loading"));
    QueueLoad("worldonly/screen"); QueueHello("worldonly/screen"); runtime().Update();
    phases.clear(); CHECK(service.BeginInteraction(world,{},callback,&phases));
    runtime().Update(); runtime().Update();
    // Reload discards document-specific raw input grants.
    env.gamepad.buttons=XInputButton::kB; runtime().Update(); runtime().Update();
    CheckReleased(); env.gamepad={};
    CHECK((phases == std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    env.refreshedMods.clear(); CHECK(env.refreshMod("acme", false) == DevViewFiles::RefreshResult::Refreshed);
    CHECK((env.refreshedMods == std::vector<std::pair<std::string,std::string>>{
        {"","acme"},{"surface-acme!screen","acme"}}));
    env.reloadCompleted={"acme"}; runtime().Update();
    CHECK(std::ranges::count(env.navigations,"acme/hud") == 2);
    CHECK(std::ranges::count(env.navigations,"acme/screen") == 2);
    CHECK(std::ranges::count(env.navigations,"acme/second") == 0);
    CHECK(std::ranges::count(env.navigations,"worldonly/screen") == 2);

    // A reload rejects a pending request for the replaced document before admission,
    // without cancelling a pending request belonging to another world view.
    phases.clear();
    std::vector<API::Surfaces::Phase> otherPhases;
    CHECK(service.BeginInteraction(world,{},callback,&phases));
    CHECK(!service.BeginInteraction(mixed,{},callback,&otherPhases)); // one pending request at a time
    env.reloadCompleted={"worldonly"}; runtime().Update();
    CHECK((phases == std::vector{API::Surfaces::Phase::Rejected}));
    const auto otherInteraction = service.BeginInteraction(mixed,{},callback,&otherPhases);
    CHECK(otherInteraction);
    env.reloadCompleted={"worldonly"}; runtime().Update();
    CHECK(otherPhases.empty());
    QueueLoad("acme/screen"); QueueHello("acme/screen");
    runtime().Update(); runtime().Update();
    CHECK((otherPhases == std::vector{API::Surfaces::Phase::Started}));
    CHECK(service.EndInteraction(otherInteraction)); runtime().Update(); CheckReleased();
    QueueLoad("worldonly/screen"); QueueHello("worldonly/screen"); runtime().Update();
    phases.clear(); CHECK(service.BeginInteraction(world,{},callback,&phases));
    runtime().Update(); // Accepted request is still waiting for its second neutral tick.
    CHECK(service.WantsInteraction()); CHECK(!runtime().IsInputCaptured());
    env.reloadCompleted={"worldonly"}; runtime().Update();
    CHECK((phases == std::vector{API::Surfaces::Phase::Rejected}));
    CheckReleased(); CHECK(!service.WantsInteraction());

    // Simulate the runtime tick while the file worker owns its refresh pin.
    // Releasing/reacquiring demand cannot detach the host or reuse its profile.
    API::Surfaces::Handle replacementWorld{};
    const auto initialized = env.rendererInitializations;
    env.duringRefreshMod = [&](std::string_view host) {
        CHECK(host == "surface-worldonly!screen");
        service.Release(world); service.Update(true);
        CHECK(service.IsInstantiated("worldonly/screen"));
        replacementWorld=service.Acquire("worldonly/screen"); CHECK(replacementWorld);
        service.Update(true);
        CHECK(env.rendererInitializations == initialized);
    };
    CHECK(service.RefreshModFiles("worldonly", false) == DevViewFiles::RefreshResult::Refreshed);
    env.duringRefreshMod={};
    const auto worldNavigations=std::ranges::count(env.navigations,"worldonly/screen");
    service.Release(replacementWorld); runtime().Update();
    CHECK(!service.IsInstantiated("worldonly/screen"));
    CHECK(std::ranges::find(env.reloadMods,"worldonly") == env.reloadMods.end());
    // A completed worker refresh for a retired surface cannot resurrect it.
    env.reloadCompleted={"worldonly"}; runtime().Update();
    CHECK(std::ranges::count(env.navigations,"worldonly/screen") == worldNavigations);

    // Failed refreshes release every pin and remain retryable on the worker.
    const auto mixedNavigations=std::ranges::count(env.navigations,"acme/screen");
    env.duringRefreshMod=[](std::string_view) { throw std::runtime_error("injected refresh failure"); };
    CHECK(service.RefreshModFiles("acme", false) == DevViewFiles::RefreshResult::Failed);
    env.duringRefreshMod={};
    CHECK(std::ranges::count(env.navigations,"acme/screen") == mixedNavigations);
    service.Release(mixed); runtime().Update();
    CHECK(!service.IsInstantiated("acme/screen"));
}

void SurfaceInputLifecycle()
{
    FixtureFiles::Write("acme/screen", R"({"manifestVersion":1,"kind":"world"})");
    PluginLoad(); PostLoad(); DataReady(); LoadHud();
    const auto overlayFailure=env.failure;
    auto& service = runtime().Surfaces();
    const auto catalogStatus = [](std::string_view viewer) -> std::string {
        if (const auto catalog = StateFor(viewer, "views")) {
            for (const auto& item : catalog->at("views"))
                if (item.at("id") == "acme/screen") return item.at("loadState").get<std::string>();
        }
        return {};
    };
    const auto lease=service.Acquire("acme/screen");
    runtime().Update();
    CHECK(catalogStatus("acme/hud") == "loading");
    QueueLoad("acme/screen"); QueueHello("acme/screen");
    // Inspect the greeting itself, before the runtime finishes its notification pass.
    env.notifications.push_back([&] { CHECK(catalogStatus("acme/screen") == "loaded"); });
    runtime().Update();
    CHECK(catalogStatus("acme/hud") == "loaded");
    CHECK(service.HasAvailableViews() && service.LoadState("acme/screen") == std::string_view("loaded"));
    std::vector<API::Surfaces::Phase> phases;
    const auto callback=+[](std::uint64_t,API::Surfaces::Phase phase,const char*,void* context) noexcept {
        static_cast<std::vector<API::Surfaces::Phase>*>(context)->push_back(phase);
    };
    const auto begin=[&] {
        const auto beforeAdmission=env.keyNeutralChecks;
        CHECK(service.BeginInteraction(lease,{},callback,&phases));
        env.keysNeutral=false; runtime().Update(); runtime().Update();
        CHECK(!runtime().IsInputCaptured());
        CHECK(env.keyNeutralChecks >= beforeAdmission+2);
        env.keysNeutral=true; runtime().Update(); runtime().Update();
        CHECK(runtime().IsInputCaptured() && env.controlsBlocked && !env.paused && !env.cursorFree);
        const auto admitted=env.keyNeutralChecks;
        env.engineFocus=true; runtime().Update();
        CHECK(env.browserFocus && env.inputTarget=="acme/screen");
        env.keysNeutral=false; runtime().Update(); runtime().Update();
        CHECK(runtime().IsInputCaptured() && env.keyNeutralChecks == admitted);
        env.keysNeutral=true;
    };
    // Loading or focus changes before activation cannot poison its first try.
    service.CancelInteraction();
    runtime().Update();
    begin();
    // Idempotent HUD opens, newly shown HUDs, and refused launcher requests do not own input.
    runtime().EnqueueOpenView("acme/hud"); runtime().Update();
    CHECK(runtime().IsInputCaptured() && phases.size()==1);
    runtime().EnqueueCloseView("acme/hud"); runtime().Update();
    runtime().EnqueueOpenView("acme/hud"); runtime().Update();
    CHECK(runtime().IsInputCaptured() && phases.size()==1 && !env.hidden.at("acme/hud"));
    api().ViewRequests().EnqueueLauncherOpen("acme/hud",1); runtime().Update();
    CHECK(runtime().IsInputCaptured() && phases.size()==1);
    // An admitted overlay menu still relinquishes surface input while its page loads.
    runtime().EnqueueOpenView("acme/menu"); runtime().Update();
    CheckReleased();
    CHECK((phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    runtime().EnqueueCloseView("acme/menu"); runtime().Update();
    phases.clear(); begin();
    CHECK(runtime().OnGameWindowKeyboard({.vk=0x1B,.down=true}));
    runtime().Update(); CheckReleased();
    CHECK((phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    phases.clear(); begin();
    env.message("acme/screen",R"({"kind":"send","name":"osfui.gamepadMode","payload":{"mode":"raw"}})");
    env.gamepad.buttons=XInputButton::kBack;
    runtime().Update(); runtime().Update(); CheckReleased();
    CHECK((phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    phases.clear(); env.gamepad={}; begin();
    env.message("acme/screen",R"({"kind":"send","name":"osfui.gamepadMode","payload":{"mode":"raw"}})");
    const auto waitForRestart=[&](int expected) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (env.restarts<expected && std::chrono::steady_clock::now()<deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            runtime().Update();
        }
        CHECK(env.restarts==expected);
    };
    // Recovery belongs to the failed host: the healthy surface keeps its document and raw mode.
    API::Request deferred{};
    CHECK(api().RegisterRequest("acme.worker", [](const API::Request& request, void* context) noexcept {
        *static_cast<API::Request*>(context) = request;
    }, &deferred));
    runtime().Update();
    env.message("acme/screen", R"({"kind":"request","name":"worker","id":"surface-reply","payload":{}})");
    CHECK(deferred.m_token);
    env.notifications.push_back([deferred] { std::thread([deferred] { deferred.Reply("42"); }).join(); });
    QueueFailure("host-connection");
    runtime().Update();
    CHECK(std::ranges::count_if(env.sent, [](const auto& msg) {
        return msg.view == "acme/screen" && msg.body.value("id","") == "surface-reply" && msg.body.at("payload") == 42;
    }) == 1);
    waitForRestart(1);
    QueueLoad("acme/hud"); QueueHello("acme/hud"); runtime().Update(); runtime().Update();
    CHECK(std::ranges::count(env.navigations,"acme/hud")==2);
    CHECK(std::ranges::count(env.navigations,"acme/screen")==1);
    env.gamepad.buttons=XInputButton::kB; runtime().Update(); runtime().Update();
    CHECK(runtime().IsInputCaptured() && phases.size()==1);
    env.gamepad={}; runtime().Update();
    // Replacing the surface's own document cancels input and clears its previous raw-mode grant.
    QueueFailure("host-connection",0,"surface-acme!screen"); runtime().Update();
    CHECK(catalogStatus("acme/hud") == "failed");
    CheckReleased();
    CHECK((phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    waitForRestart(2);
    env.restartPending["surface-acme!screen"] = true;
    runtime().Update();
    CHECK(env.restarts == 2 && !runtime().IsInputCaptured());
    env.restartPending["surface-acme!screen"] = false;
    QueueLoad("acme/screen"); QueueHello("acme/screen"); runtime().Update();
    CHECK(std::ranges::count(env.navigations,"acme/screen")==2);
    phases.clear(); begin();
    env.gamepad.buttons=XInputButton::kB; runtime().Update(); runtime().Update();
    CheckReleased();
    CHECK((phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    phases.clear(); env.gamepad={}; begin();
    // An unavailable overlay rejects its menu open without canceling the healthy surface.
    overlayFailure({.stage="test-permanent",.description="EXPECTED TEST: overlay unavailable"});
    runtime().EnqueueOpenView("acme/menu"); runtime().Update();
    CHECK(runtime().IsInputCaptured() && phases.size()==1);
    env.gameWindowActive=false; runtime().Update(); CheckReleased();
    CHECK((phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    service.Release(lease); runtime().Update();
    CHECK(service.LoadState("acme/screen") == std::string_view("unloaded"));
}

void SurfaceFullscreenLifecycle()
{
    FixtureFiles::Write("acme/tv", R"({"manifestVersion":1,"kind":"world","width":1280,"height":720,"fullscreen":true})");
    FixtureFiles::Write("acme/screen", R"({"manifestVersion":1,"kind":"world"})");
    PluginLoad(); PostLoad(); DataReady(); LoadHud();
    auto& service = runtime().Surfaces();
    const auto screen=service.Acquire("acme/screen");
    runtime().Update();
    struct Seen { std::vector<API::Surfaces::Phase> phases; std::string reason; } seen;
    const auto callback=+[](std::uint64_t,API::Surfaces::Phase phase,const char* reason,void* context) noexcept {
        auto& s=*static_cast<Seen*>(context); s.phases.push_back(phase); s.reason=reason ? reason : "";
    };
    const API::Surfaces::InteractionOptions fullscreen{.presentation=API::Surfaces::Presentation::Fullscreen};
    CHECK(!service.BeginInteraction(screen,{.presentation=static_cast<API::Surfaces::Presentation>(7)},callback,&seen));

    // Views must opt in to fullscreen.
    CHECK(service.BeginInteraction(screen,fullscreen,callback,&seen));
    runtime().Update();
    CHECK((seen.phases==std::vector{API::Surfaces::Phase::Rejected}) && seen.reason=="fullscreen-unsupported");
    seen={};
    service.Release(screen); runtime().Update();
    CHECK(!service.IsInstantiated("acme/screen"));

    const auto tv=service.Acquire("acme/tv");
    runtime().Update(); QueueLoad("acme/tv"); QueueHello("acme/tv"); runtime().Update();
    CHECK(service.LoadState("acme/tv") == std::string_view("loaded"));

    CHECK(service.BeginInteraction(tv,fullscreen,callback,&seen));
    runtime().Update(); runtime().Update(); env.engineFocus=true; runtime().Update();
    CHECK((seen.phases==std::vector{API::Surfaces::Phase::Started}));
    CHECK(runtime().IsInputCaptured() && service.FullscreenActive() && env.inputTarget=="acme/tv");
    CHECK(env.paused && env.cursorFree && env.surfacePointerInput && env.compositorFullscreen);

    // A 16:9 surface on a 16:10 client: 80 px bars above and below at 2560x1600.
    runtime().OnGameWindowMouseAbsolute(1280,800,2560,1600);
    runtime().OnGameWindowMouseButton(0,true); runtime().OnGameWindowMouseButton(0,false);
    CHECK(env.mouse.size()==2 && env.mouse[0].x==640 && env.mouse[0].y==360 && env.mouse[0].down && !env.mouse[1].down);
    env.mouse.clear();
    runtime().OnGameWindowMouseAbsolute(1280,40,2560,1600); // top bar
    runtime().OnGameWindowMouseButton(0,true); runtime().OnGameWindowMouseButton(0,false);
    CHECK(env.mouse.size()==1 && !env.mouse[0].down); // bars swallow presses, never releases

    CHECK(runtime().OnGameWindowKeyboard({.vk=0x1B,.down=true}));
    runtime().Update(); CheckReleased();
    CHECK((seen.phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    CHECK(!service.FullscreenActive() && !env.surfacePointerInput && !env.compositorFullscreen);
    env.mouse.clear();
    runtime().OnGameWindowMouseButton(0,true);
    CHECK(env.mouse.empty());

    // A fullscreen heap or texture failure ends this interaction and permits a fresh attempt.
    seen={};
    CHECK(service.BeginInteraction(tv,fullscreen,callback,&seen));
    runtime().Update(); runtime().Update();
    CHECK(service.FullscreenActive() && env.paused && runtime().IsInputCaptured());
    env.fullscreenFailed=true;
    runtime().Update();
    CHECK((seen.phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    CHECK(seen.reason=="fullscreen-unavailable" && !service.FullscreenActive() && !env.compositorFullscreen);
    CHECK(!env.surfacePointerInput && !env.compositorFailed);
    CheckReleased();

    // A cached pipeline failure must release independent fullscreen capture too.
    seen={};
    CHECK(service.BeginInteraction(tv,fullscreen,callback,&seen));
    runtime().Update(); runtime().Update();
    CHECK(service.FullscreenActive() && env.paused && runtime().IsInputCaptured());
    env.compositorFailed=true;
    runtime().Update();
    CHECK((seen.phases==std::vector{API::Surfaces::Phase::Started,API::Surfaces::Phase::Ended}));
    CHECK(seen.reason=="fullscreen-unavailable" && !service.FullscreenActive() && !env.surfacePointerInput && !env.compositorFullscreen);
    CheckReleased();
    seen={};
    CHECK(service.BeginInteraction(tv,fullscreen,callback,&seen));
    runtime().Update();
    CHECK((seen.phases==std::vector{API::Surfaces::Phase::Rejected}) && seen.reason=="fullscreen-unavailable");
    CheckReleased();

    // In-world interactions on the same view stay pointerless and unpaused.
    seen={};
    CHECK(service.BeginInteraction(tv,{},callback,&seen));
    runtime().Update(); runtime().Update();
    CHECK((seen.phases==std::vector{API::Surfaces::Phase::Started}));
    CHECK(!service.FullscreenActive() && !env.paused && !env.cursorFree && !env.surfacePointerInput && !env.compositorFullscreen);
    service.CancelInteraction(); runtime().Update(); CheckReleased();
    service.Release(tv); runtime().Update();
}

void DevPendingOpenReload()
{
    // Direct cold first-open: a dev reload arriving during Loading must not cancel activation.
    env.preparedFrameReady = false;
    runtime().EnqueueOpenView("devmenu/panel");
    runtime().Update();
    CHECK(std::ranges::count(env.navigations, "devmenu/panel") == 1);
    CHECK(!runtime().IsInputCaptured());
    CHECK(std::ranges::find(env.reloadMods, "devmenu") != env.reloadMods.end());

    env.reloadCompleted = { "devmenu" };
    runtime().Update();
    CHECK(std::ranges::count(env.navigations, "devmenu/panel") == 2);
    CHECK(!runtime().IsInputCaptured());

    QueueLoad("devmenu/panel");
    env.preparedFrameReady = true;
    runtime().Update();
    CHECK(runtime().IsInputCaptured() && env.inputTarget == "devmenu/panel");
    runtime().EnqueueCloseView("devmenu/panel");
    runtime().Update();
    CheckReleased();

    // Direct reopen: a dev reload arriving during Rendering resets preparation and still opens.
    env.preparedFrameReady = false;
    runtime().EnqueueOpenView("devmenu/panel");
    runtime().Update();
    CHECK(!env.hidden.at("devmenu/panel") && !runtime().IsInputCaptured());
    env.reloadCompleted = { "devmenu" };
    runtime().Update();
    CHECK(std::ranges::count(env.navigations, "devmenu/panel") == 3);
    CHECK(env.hidden.at("devmenu/panel") && !runtime().IsInputCaptured());
    QueueLoad("devmenu/panel");
    runtime().Update();
    CHECK(!env.hidden.at("devmenu/panel") && !runtime().IsInputCaptured());
    env.preparedFrameReady = true;
    runtime().Update();
    CHECK(runtime().IsInputCaptured() && env.inputTarget == "devmenu/panel");
    runtime().EnqueueCloseView("devmenu/panel");
    runtime().Update();
    CheckReleased();

    // Launcher open: a dev reload during Loading preserves the pending launcher request.
    env.launcher.completions.clear();
    env.preparedFrameReady = false;
    api().ViewRequests().EnqueueLauncherOpen("devmenu/launcher", 41);
    runtime().Update();
    CHECK(std::ranges::count(env.navigations, "devmenu/launcher") == 1);
    env.reloadCompleted = { "devmenu" };
    runtime().Update();
    CHECK(std::ranges::count(env.navigations, "devmenu/launcher") == 2);
    CHECK(env.launcher.completions.empty());
    QueueLoad("devmenu/launcher");
    env.preparedFrameReady = true;
    runtime().Update();
    CHECK(env.launcher.completions.size() == 1);
    CHECK(env.launcher.completions[0].requestId == 41 && env.launcher.completions[0].ready);
    env.launcher.completions[0].afterClose("devmenu", "devmenu/launcher", 41, env.launcher.completions[0].context);
    runtime().Update();
    CHECK(runtime().IsInputCaptured() && env.inputTarget == "devmenu/launcher");
    runtime().EnqueueCloseView("devmenu/launcher");
    runtime().Update();
    CheckReleased();

    // Launcher open: a dev reload during Ready (after Settings accepted completion) opens directly once reloaded.
    env.launcher.completions.clear();
    env.preparedFrameReady = true;
    api().ViewRequests().EnqueueLauncherOpen("devmenu/launcher", 42);
    runtime().Update();
    CHECK(env.launcher.completions.size() == 1 && env.launcher.completions[0].ready);
    env.reloadCompleted = { "devmenu" };
    runtime().Update();
    CHECK(std::ranges::count(env.navigations, "devmenu/launcher") == 3);
    CHECK(!runtime().IsInputCaptured());
    env.launcher.completions[0].afterClose("devmenu", "devmenu/launcher", 42, env.launcher.completions[0].context);
    runtime().Update();
    CHECK(env.launcher.completions.size() == 1 && !runtime().IsInputCaptured());
    QueueLoad("devmenu/launcher");
    env.preparedFrameReady = true;
    runtime().Update();
    CHECK(env.launcher.completions.size() == 1);
    CHECK(runtime().IsInputCaptured() && env.inputTarget == "devmenu/launcher");
    runtime().EnqueueCloseView("devmenu/launcher");
    runtime().Update();
    CheckReleased();

    // A replacement frame can also finish first. Keep Settings in control until its matching
    // after-close, including when a delayed callback from the previous request arrives.
    env.launcher.completions.clear();
    api().ViewRequests().EnqueueLauncherOpen("devmenu/launcher", 44);
    runtime().Update();
    CHECK(env.launcher.completions.size() == 1 && env.launcher.completions[0].ready);
    env.reloadCompleted = { "devmenu" };
    runtime().Update();
    QueueLoad("devmenu/launcher");
    env.preparedFrameReady = true;
    runtime().Update();
    CHECK(!runtime().IsInputCaptured() && env.launcher.completions.size() == 1);
    const auto completion = env.launcher.completions[0];
    completion.afterClose("devmenu", "devmenu/launcher", 42, completion.context);
    runtime().Update();
    CHECK(!runtime().IsInputCaptured());
    completion.afterClose("devmenu", "devmenu/launcher", 44, completion.context);
    runtime().Update();
    CHECK(runtime().IsInputCaptured() && env.inputTarget == "devmenu/launcher");
    runtime().EnqueueCloseView("devmenu/launcher");
    runtime().Update();
    CheckReleased();

    // A failed reload during a pending open still fails cleanly instead of hanging.
    env.launcher.completions.clear();
    env.preparedFrameReady = false;
    api().ViewRequests().EnqueueLauncherOpen("devmenu/launcher", 43);
    runtime().Update();
    env.reloadCompleted = { "devmenu" };
    runtime().Update();
    env.notifications.push_back([] {
        env.hosts.at("").load({ .viewId = "devmenu/launcher", .failed = true,
            .url = "https://local/index.html", .description = "ERR_FILE_NOT_FOUND", .errorCode = -6 });
    });
    runtime().Update();
    CHECK(env.launcher.completions.size() == 1);
    CHECK(env.launcher.completions[0].requestId == 43 && !env.launcher.completions[0].ready);
    CHECK(env.launcher.completions[0].reason == "ERR_FILE_NOT_FOUND");
}

int main(int argc, char** argv)
{
    // One scenario per process: Runtime and BridgeApi deliberately have process lifetimes.
    const std::string_view scenario = argc > 1 ? argv[1] : "normal";
    expectedCef = argc > 2 && std::string_view(argv[2]) == "cef";
    FixtureFiles files;
    SettingsTest::Install(&env.settings, &env.diagnostics, &env.launcher);
    if (scenario == "stale-selection") {
        // Files left by older editions cannot override the compiled backend.
        std::ofstream(env.dataDir / "backend.json") << (expectedCef
            ? R"({"schemaVersion":1,"backend":"webview2"})"
            : R"({"schemaVersion":1,"backend":"cef"})");
        NormalLifecycle();
    }
    else if (scenario == "hud-menu-reopen") HudMenuReopen();
    else if (scenario == "session-isolation") SessionIsolation();
    else if (scenario == "load-during-drain") LoadDuringDrain();
    else if (scenario == "menu-session") MenuSession();
    else if (scenario == "reset-input") ResetActiveInput();
    else if (scenario == "reset-settlement") ResetDuringSettlement();
    else if (scenario == "retry-exhaustion") RetryExhaustion();
    else if (scenario == "pipeline-failure") {
        PluginLoad();
        PostLoad();
        DataReady();
        LoadHud();
        env.revealFrameReady = true;
        OpenMenu();
        env.compositorFailed = true; // the active UI format cannot be drawn
        runtime().Update();
        CheckReleased();
        CHECK(!env.compositorVisible && !runtime().IsVisible() && !api().IsReady());
        runtime().EnqueueOpenView("acme/menu");
        runtime().Update();
        CHECK(!runtime().IsInputCaptured() && !env.restarts);
    }
    else if (scenario == "surface-input") SurfaceInputLifecycle();
    else if (scenario == "surface-reload") SurfaceReloadLifecycle();
    else if (scenario == "surface-fullscreen") SurfaceFullscreenLifecycle();
    else if (scenario == "surfaces") SurfaceLifecycle();
    else if (scenario == "normal") {
        env.settings.values["cefPrototype"] = true; // Obsolete setting cannot override the installed edition.
        NormalLifecycle();
        ConcurrentPointerPackets();
    }
    else if (scenario == "developer-mode") {
        FixtureFiles::Write("devmenu/panel", R"({"manifestVersion":1,"kind":"menu"})");
        FixtureFiles::Write("devmenu/launcher", R"({"manifestVersion":1,"kind":"menu","launcher":true})");
        env.settings.values["developerMode"] = true;
        NormalLifecycle();
        DevPendingOpenReload();
    }
    else if (scenario == "missing-settings" || scenario == "renderer-init-failure") StartupFailure(scenario);
    else if (scenario == "input-hook-failure" || scenario == "focus-menu-failure" || scenario == "menu-events-failure") InputFailure(scenario);
    else if (scenario == "suppression-failure") SuppressionFailure();
    else if (scenario == "recovery" || scenario == "game-device-failure") Recovery(scenario == "recovery");
    else CHECK(false);
    std::printf("runtime_lifecycle_tests (%.*s): %d checks, %d failures\n", static_cast<int>(scenario.size()), scenario.data(), g_checks, g_failures);
    return g_failures ? 1 : 0;
}
