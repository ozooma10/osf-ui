#include "API/BridgeApi.h"
#include "Bridge/MessageBridge.h"
#include "Bridge/RetainedStateStore.h"
#include "BrowserMessages.h"
#include "Core/Log.h"
#include "Input/RelativePointerSession.h"
#include "Render/SharedFrameState.h"

#include <iostream>
#include <stdexcept>

namespace OSFUI::Log
{
    bool DebugEnabled() { return false; }
    void WarnOnce(std::once_flag&, std::string_view) {}
}

namespace
{
    using Json = nlohmann::json;
    using Clock = std::chrono::steady_clock;

    constexpr int measuredBatches = 21;
    template <class Operation, class Prepare = decltype([] {})>
    Json Measure(int iterations, Operation operation, Prepare prepare = {})
    {
        std::vector<double> batches;
        for (int batch = 0; batch <= measuredBatches; ++batch) {
            prepare();
            const auto start = Clock::now();
            for (int i = 0; i < iterations; ++i) operation(i);
            const auto elapsed = std::chrono::duration<double, std::micro>(Clock::now() - start);
            if (batch) batches.push_back(elapsed.count() / iterations);
        }
        return {{"iterations_per_batch", iterations}, {"batch_mean_us", batches}};
    }

    Json Profile()
    {
        Json results;
        std::size_t sends = 0;
        OSFUI::MessageBridge bridge([&](auto, std::string_view message) {
            if (message.empty()) throw std::runtime_error("Empty wire message");
            ++sends;
        });
        auto& api = OSFUI::API::BridgeApi::Get();
        std::vector<std::string> catalog;
        for (int i = 0; i < 128; ++i) catalog.push_back(std::format("provider{}/menu", i));
        api.AttachBridge(bridge);
        api.SetViewCatalog(catalog);
        api.SetViewInstantiated(catalog.back(), true);
        api.SetBridgeAvailability(true);
        for (int i = 0; i < 256; ++i) {
            if (!api.EmitEvent(catalog[i % 127].c_str(), "notice", "{}"))
                throw std::runtime_error("Failed to queue benchmark events");
        }
        api.PumpRuntimeCallbacks();
        results["parked_callback_tick"] = Measure(5000, [&](int) {
            api.PumpRuntimeCallbacks();
            api.PumpRuntimeCallbacks();
        });
        if (sends) throw std::runtime_error("Parked events delivered to an unopened page");

        Json inventory = Json::array();
        for (int i = 0; i < 512; ++i)
            inventory.push_back({{"id", i}, {"name", "Inventory test item " + std::to_string(i)},
                {"count", i % 16 + 1}, {"equipped", i % 5 == 0}});
        OSFUI::RetainedStateStore store;
        store.Set("inventory", "items", Json(inventory));
        constexpr int replacements = 24;
        std::vector<Json> incoming;
        results["inventory_replace_retained"] = Measure(replacements, [&](int i) {
            if (!store.Set("inventory", "items", std::move(incoming[i])))
                throw std::runtime_error("Existing inventory rejected");
        }, [&] { incoming.assign(replacements, inventory); });
        if (store.Find("inventory")->front().value != inventory)
            throw std::runtime_error("Wrong retained inventory");

        std::unordered_set<std::string> views;
        for (int i = 0; i < 8; ++i) {
            auto id = std::format("inventory/panel-{}", i);
            bridge.OnViewCreated(id);
            views.insert(id);
        }
        const auto publish = [&](int) { bridge.PublishState(views, "inventory", "items", inventory); };
        results["inventory_before_hello"] = Measure(1000, publish);
        if (sends) throw std::runtime_error("Delivered state before hello");
        for (const auto& view : views)
            bridge.HandleWebMessage(view, R"({"kind":"send","name":"osfui.hello","payload":{}})");
        const auto priorSends = sends;
        constexpr int activeIterations = 24;
        results["inventory_eight_pages"] = Measure(activeIterations, publish);
        if (sends - priorSends != (measuredBatches + 1) * activeIterations * views.size())
            throw std::runtime_error("Incorrect inventory delivery count");

        osfui::browser::msg::Mouse mouse;
        std::size_t wireBytes = 0;
        results["mouse_wire_encode"] = Measure(5000, [&](int i) {
            mouse.x = i % 1920;
            mouse.y = i % 1080;
            wireBytes += osfui::browser::msg::Encode(mouse).size();
        });
        if (!wireBytes) throw std::runtime_error("Mouse encoder produced no output");

        struct PointerTotals { int updates{}, dx{}, dy{}; } totals;
        const auto observe = [](const char*, OSFUI::API::RelativePointerPhase phase,
            float dx, float dy, float, void* context) noexcept {
            if (phase != OSFUI::API::RelativePointerPhase::kUpdate) return;
            auto& totals = *static_cast<PointerTotals*>(context);
            ++totals.updates;
            totals.dx += static_cast<int>(dx);
            totals.dy += static_cast<int>(dy);
        };
        const char* pointerView = "inventory/pointer-panel";
        OSFUI::RelativePointerSession pointer;
        if (!api.RegisterRelativePointer(pointerView, observe, &totals) || !pointer.Begin(pointerView))
            throw std::runtime_error("Cannot register relative pointer consumer");
        constexpr int pointerIterations = 5000;
        results["relative_pointer_eight_packets"] = Measure(pointerIterations, [&](int) {
            for (int packet = 0; packet < 8; ++packet)
                if (!pointer.AccumulateMotion(1, -1)) throw std::runtime_error("Lost relative pointer capture");
            pointer.Drain();
        });
        pointer.End(pointerView);
        api.UnregisterRelativePointer(pointerView);
        if (totals.updates != (measuredBatches + 1) * pointerIterations || totals.dx != 8 * totals.updates || totals.dy != -totals.dx)
            throw std::runtime_error("Lost or split relative pointer packets");

        OSFUI::SharedFrameState frames;
        OSFUI::SharedRingDesc ring;
        ring.generation = 1;
        ring.slotCount = 3;
        ring.width = 1920;
        ring.height = 1080;
        frames.BeginRing(ring);
        frames.SetVisible(true);
        frames.SetPresentation(1, true);
        std::uint64_t serial = 0;
        constexpr std::uintptr_t list = 1;
        results["frame_publish_to_retire"] = Measure(5000, [&](int) {
            const auto slot = static_cast<std::uint32_t>(serial % ring.slotCount);
            ++serial;
            if (frames.Publish(slot, serial, ring.width, ring.height, 1) !=
                OSFUI::SharedFrameState::PublishResult::Accepted)
                throw std::runtime_error("Frame slot stayed busy");
            const auto frame = frames.Record(list, 1, serial);
            if (!frame || frame->frameIndex != serial) throw std::runtime_error("Wrong frame selected");
            frames.Submitted({&list, 1}, 2, serial);
            frames.Completed(2, serial);
            const auto releases = frames.TakeReleases();
            if (serial > 1 && releases[(slot + ring.slotCount - 1) % ring.slotCount] != serial - 1)
                throw std::runtime_error("Missing previous frame release");
        });
        return results;
    }
}

int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc != 2) throw std::runtime_error("Pass an output JSON path");
        auto result = Profile();
        std::ofstream out{std::filesystem::path(argv[1])};
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << result.dump(2) << '\n';
        out.close();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
