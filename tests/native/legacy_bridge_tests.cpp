#include "Compat/V1/LegacyBridge.h"
#include "API/BridgeApi.h"
#include "Bridge/MessageBridge.h"
#include "Core/Paths.h"
#include "SettingsServices.h"
#include "vendor/OSFSettings_Providers.h"
#include "vendor/OSFSettingsRegistry.h"
#include "check.h"
#include <future>

extern "C" void* OSFUI_RequestBridge(std::uint32_t) noexcept;

namespace OSFUI::Paths
{
    const std::filesystem::path& DataDir()
    {
        static const auto root = std::filesystem::temp_directory_path() /
            ("osfui-legacy-bridge-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())) / "OSF" / "UI";
        return root;
    }
}
namespace OSFUI::Log { bool DebugEnabled() { return false; } }

namespace
{
    using namespace OSFSettings::API;
    struct CameraSettings : SettingsTest::Settings
    {
        std::uint32_t toggle = 0x73; // F4
        int snapshots{};
        Status ReadRegistry(const char* mod, RegistryFn callback, void* context) noexcept override
        {
            ++snapshots;
            CHECK(std::string_view(mod) == "somaticcamera.sf");
            SettingView setting{};
            setting.key = {"iToggleKey", 10};
            setting.type = SettingType::Key;
            setting.value.key = toggle;
            GroupView group{};
            group.settings = &setting; group.settingCount = 1;
            ModView camera{};
            camera.groups = &group; camera.groupCount = 1;
            callback({&camera, 1}, context);
            return Status::Ok;
        }
    };
    struct Providers : OSFSettings::API::Providers::IProviders
    {
        struct KeyCallback { HotkeyFn fn; void* user; };
        Subscription nextKey{1};
        std::map<Subscription, KeyCallback> keys;
        Status Register(const char*, const char*, const char*, OSFSettings::API::Providers::SaveFn,
            void*, OSFSettings::API::Providers::Registration*) noexcept override { return Status::Ok; }
        Status Unregister(OSFSettings::API::Providers::Registration) noexcept override { return Status::Ok; }
        Status SubscribeKey(const char*, const char*, HotkeyFn fn, void* user, Subscription* token) noexcept override {
            *token = nextKey++;
            keys.emplace(*token, KeyCallback{fn, user});
            return Status::Ok;
        }
        Status UnsubscribeKey(Subscription token) noexcept override { keys.erase(token); return Status::Ok; }
        void Press(Subscription token) {
            const auto callback = keys.at(token);
            callback.fn("somaticcamera.sf", "key", callback.user);
        }
    } providers;

    void* RequestProviders(std::uint32_t need, std::uint32_t* actual) noexcept
    {
        *actual = Supports(kVersion, need) ? kVersion : 0;
        return *actual ? &providers : nullptr;
    }
}

int main()
{
    using namespace OSFUI::Compat::V1;
    CameraSettings settings;
    SettingsTest::Install(&settings, nullptr);
    REX::W32::test::procLookup = [](void*, const char* name) noexcept -> void* {
        if (std::string_view(name) == "OSFSettings_RequestAPI") return reinterpret_cast<void*>(&SettingsTest::RequestSettings);
        if (std::string_view(name) == "OSFSettings_RequestProvidersAPI") return reinterpret_cast<void*>(&RequestProviders);
        return nullptr;
    };

    // SomaticCameraSF 1.0.0.4 requests 1.8 before subscribing via slot 9.
    auto* bridge = static_cast<IOSFUIBridge*>(OSFUI_RequestBridge(0x10008));
    CHECK(bridge != nullptr);
    if (!bridge) return g_failures;
    CHECK(bridge->GetInterfaceVersion() == 0x10008);
    for (std::uint32_t minor = 0; minor <= 8; ++minor) CHECK(OSFUI_RequestBridge(0x10000 | minor) == bridge);
    CHECK(OSFUI_RequestBridge(0x10009) == nullptr);
    CHECK(OSFUI_RequestBridge(0x20000) == nullptr);
    CHECK(OSFUI_RequestBridge(0x00008) == nullptr);

    std::vector<std::string> received;
    const auto token = bridge->SubscribeSettings("somaticcamera.sf",
        [](const char* mod, const char* key, const char* json, void* context) noexcept {
            CHECK(std::string_view(mod) == "somaticcamera.sf");
            CHECK(std::string_view(key) == "iToggleKey");
            static_cast<std::vector<std::string>*>(context)->emplace_back(json);
        }, &received);
    CHECK(token != 0);
    Initialize();
    Pump();
    CHECK(received == std::vector<std::string>{"\"F4\""});
    CHECK(settings.changed != nullptr);
    if (!settings.changed) return g_failures;
    settings.toggle = 0x75; // F6
    settings.changed("somaticcamera.sf", "iToggleKey", settings.changedUser);
    Pump();
    CHECK(received.size() == 2 && received.back() == "\"F6\"");
    Pump();
    CHECK(received.size() == 2);
    CHECK(settings.snapshots == 2);
    bridge->UnsubscribeSettings(token);
    CHECK(settings.changed == nullptr);

    // An input burst survives until Pump; self-removal cancels the rest of the burst.
    struct KeyListener { IOSFUIBridge* bridge; std::uint32_t token{}; int calls{}; } keys{bridge};
    keys.token = bridge->SubscribeHotkey("somaticcamera.sf", "key",
        [](const char*, const char*, void* context) noexcept {
            auto& key = *static_cast<KeyListener*>(context);
            if (++key.calls == 2) key.bridge->UnsubscribeHotkey(key.token);
        }, &keys);
    for (int i = 0; i < 3; ++i) providers.Press(1);
    Pump(); Pump();
    CHECK(keys.calls == 2 && providers.keys.empty());

    // Listener A wakes B while C already has a press. All three run in token order.
    struct OrderedKey { char name; std::string& delivered; Subscription wake{}; };
    std::string delivered;
    OrderedKey a{'A', delivered, providers.nextKey + 1}, b{'B', delivered}, c{'C', delivered};
    const auto firstKey = providers.nextKey;
    const auto onOrderedKey = [](const char*, const char*, void* context) noexcept {
        auto& key = *static_cast<OrderedKey*>(context);
        key.delivered.push_back(key.name);
        if (key.wake) providers.Press(key.wake);
    };
    const auto aToken = bridge->SubscribeHotkey("somaticcamera.sf", "a", onOrderedKey, &a);
    const auto bToken = bridge->SubscribeHotkey("somaticcamera.sf", "b", onOrderedKey, &b);
    const auto cToken = bridge->SubscribeHotkey("somaticcamera.sf", "c", onOrderedKey, &c);
    providers.Press(firstKey);
    providers.Press(firstKey + 2);
    Pump();
    CHECK(delivered == "ABC");
    bridge->UnsubscribeHotkey(aToken); bridge->UnsubscribeHotkey(bToken); bridge->UnsubscribeHotkey(cToken);

    // Another thread can use the bridge during a consumer callback. Removing this
    // listener must still wait for the callback's caller-owned context to be released.
    using namespace std::chrono_literals;
    struct BlockingListener { std::promise<void> entered, finish; } blocking;
    const auto blockingToken = bridge->SubscribeSettings("somaticcamera.sf",
        [](const char*, const char*, const char*, void* context) noexcept {
            auto& blocked = *static_cast<BlockingListener*>(context);
            blocked.entered.set_value();
            blocked.finish.get_future().wait();
        }, &blocking);
    auto pumping = std::async(std::launch::async, [] { Pump(); });
    blocking.entered.get_future().wait();
    auto lookup = std::async(std::launch::async, [&] {
        bool value{};
        return bridge->GetSettingBool("somaticcamera.sf", "developerMode", &value);
    });
    CHECK(lookup.wait_for(2s) == std::future_status::ready);
    std::promise<void> removing;
    auto removal = std::async(std::launch::async, [&] {
        removing.set_value();
        bridge->UnsubscribeSettings(blockingToken);
    });
    removing.get_future().wait();
    CHECK(removal.wait_for(25ms) == std::future_status::timeout);
    // A concurrent duplicate removal on the same token returns cleanly without racing unsubscribe.
    bridge->UnsubscribeSettings(blockingToken);
    blocking.finish.set_value();
    pumping.get(); removal.get();
    CHECK(lookup.get() && !settings.changed);

    // Accepting 1.8 also promises its appended retained-state slot.
    CHECK(bridge->SetViewState("somaticcamera.sf", "camera", "{\"active\":true}"));
    auto state = OSFUI::API::BridgeApi::Get().TakePendingState();
    CHECK(state.size() == 1);
    CHECK(state[0].mod == "somaticcamera.sf" && state[0].key == "camera" && state[0].value["active"] == true);
    CHECK(!bridge->SetViewState("somaticcamera.sf", "camera", "invalid json"));

    // The frozen singleton setter still delivers, replaces and clears its callback.
    auto& api = OSFUI::API::BridgeApi::Get();
    OSFUI::MessageBridge messages([](std::string_view, std::string_view) {});
    int originalCalls = 0, replacementCalls = 0;
    const auto countReady = [](void* context) noexcept { ++*static_cast<int*>(context); };
    bridge->SetReadyCallback(countReady, &originalCalls);
    api.PumpRuntimeCallbacks();
    CHECK(originalCalls == 0);
    api.AttachBridge(messages);
    api.PumpRuntimeCallbacks();
    CHECK(originalCalls == 0);
    api.SetBridgeAvailability(true);
    api.PumpRuntimeCallbacks();
    CHECK(originalCalls == 1);
    api.SetBridgeAvailability(true);
    api.PumpRuntimeCallbacks();
    CHECK(originalCalls == 1); // Unchanged availability does not replay.
    bridge->SetReadyCallback(countReady, &replacementCalls);
    CHECK(replacementCalls == 0); // Late registration is never invoked inline.
    api.PumpRuntimeCallbacks();
    CHECK(originalCalls == 1 && replacementCalls == 1);
    api.SetBridgeAvailability(false);
    api.PumpRuntimeCallbacks();
    CHECK(replacementCalls == 1);
    api.SetBridgeAvailability(true);
    api.PumpRuntimeCallbacks();
    CHECK(originalCalls == 1 && replacementCalls == 2);
    api.SetViewInstantiated("somaticcamera.sf/camera", true);
    api.SetViewInstantiated("somaticcamera.sf/camera", true);
    api.PumpRuntimeCallbacks();
    CHECK(replacementCalls == 3); // Recreation replays; changes before dispatch coalesce.
    api.PumpRuntimeCallbacks();
    CHECK(replacementCalls == 3);
    bridge->SetReadyCallback(nullptr, nullptr);
    api.SetViewInstantiated("somaticcamera.sf/camera", true);
    api.PumpRuntimeCallbacks();
    CHECK(originalCalls == 1 && replacementCalls == 3);

    struct SelfClearing { IOSFUIBridge* bridge; int calls{}; } self{ bridge };
    bridge->SetReadyCallback([](void* context) noexcept {
        auto& value = *static_cast<SelfClearing*>(context);
        ++value.calls;
        value.bridge->SetReadyCallback(nullptr, nullptr);
    }, &self);
    api.PumpRuntimeCallbacks();
    CHECK(self.calls == 1);
    api.SetViewInstantiated("somaticcamera.sf/camera", true);
    api.PumpRuntimeCallbacks();
    CHECK(self.calls == 1);
    api.SetBridgeAvailability(false);
    return g_failures;
}
