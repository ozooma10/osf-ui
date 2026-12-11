#include "World/ScreenBindingRuntime.h"
#include "World/ScreenBindings.h"
#include "World/ScreenFormId.h"
#include "Extension.h"
#include "RE/E/Events.h"
#include "RE/T/TESDataHandler.h"
#include "RE/T/TESFile.h"
#include "RE/T/TESObjectACTI.h"
#include "Core/StringUtil.h"
#include "Core/Json.h"
#include <atomic>
#include <charconv>
#include <cstring>
#include <optional>
#include <string_view>
#include "REL/ASM.h"
#include "REL/Trampoline.h"

namespace OSFUI::ScreenBindingRuntime
{
    namespace
    {
        bool installed{};
        std::atomic_bool enabled{};
        std::vector<std::string> viewIds;
        using Setup = void (*)(RE::TESForm*, RE::TESObjectREFR*, RE::NiPointer<RE::NiAVObject>*, std::uintptr_t);
        using LoadModel = void (*)(RE::TESForm*, RE::TESObjectREFR*, RE::NiPointer<RE::NiAVObject>*, RE::NiPointer<RE::NiAVObject>*, bool, float, void*);
        std::atomic<Setup> setup{};
        std::atomic<LoadModel> load{};
        thread_local RE::NiAVObject* cached{};

        struct LoadedSlot { ScreenFormId::Tier tier; std::uint32_t slot; };

        // Full plugins carry their own compile index; medium and small plugins are
        // identified by their position within their own tier's array. Tier order and
        // this slot derivation are proven in OSF RE (NpcAppearanceProbe,
        // StarmapCruiseProbe) against 1.16.242.
        std::optional<LoadedSlot> FindLoadedPlugin(const RE::TESDataHandler& handler, std::string_view plugin)
        {
            const auto& collection = handler.compiledFileCollection;
            const auto matches = [&](const RE::TESFile* file) {
                return file && StringUtil::EqualsCaseInsensitiveAscii(file->fileName, plugin);
            };
            for (const auto* loaded : collection.files)
                if (matches(loaded) && loaded->compileIndex < 0xFD)
                    return LoadedSlot{ScreenFormId::Tier::Full, loaded->compileIndex};
            for (std::uint32_t slot{}; slot < collection.mediumFiles.size(); ++slot)
                if (matches(collection.mediumFiles[slot]))
                    return LoadedSlot{ScreenFormId::Tier::Medium, slot};
            for (std::uint32_t slot{}; slot < collection.smallFiles.size(); ++slot)
                if (matches(collection.smallFiles[slot]))
                    return LoadedSlot{ScreenFormId::Tier::Small, slot};
            return std::nullopt;
        }

        std::vector<std::uint32_t> RegisteredBases()
        {
            std::vector<std::uint32_t> result;
            auto* handler = RE::TESDataHandler::GetSingleton();
            const auto folder = Extension::DataDir() / "screens";
            std::error_code ec;
            if (!handler || !std::filesystem::is_directory(folder, ec) || ec) return result;
            std::filesystem::directory_iterator it(folder, ec);
            if (ec) {
                REX::ERROR("ScreenBindingRuntime: could not enumerate '{}': {}", folder.string(), ec.message());
                return result;
            }
            for (const std::filesystem::directory_iterator end; it != end; it.increment(ec)) {
                if (ec) {
                    REX::ERROR("ScreenBindingRuntime: directory iteration failed in '{}': {}", folder.string(), ec.message());
                    break;
                }
                const auto& file = *it;
                std::error_code entryEc;
                const bool regular = file.is_regular_file(entryEc);
                if (entryEc || !regular || file.path().extension() != ".json") continue;
                const auto size = file.file_size(entryEc);
                if (entryEc || size > 65536) continue;
                try {
                    const auto document = Json::ParseFile(file.path());
                    if (!document || document->at("version") != 1 || !document->at("bases").is_array() ||
                        document->at("bases").size() > 256) throw std::runtime_error("invalid screen catalogue");
                    for (const auto& entry : document->at("bases")) {
                        const auto plugin = entry.at("plugin").get<std::string>();
                        const auto localText = entry.at("formId").get<std::string>();
                        const auto profile = entry.at("profile").get<std::string>();
                        std::uint32_t local{};
                        const auto parsed = std::from_chars(localText.data(), localText.data() + localText.size(), local, 16);
                        if ((profile != "display-screen5" && profile != "full-uv") || plugin.empty() || plugin.find_first_of("/\\:") != plugin.npos ||
                            parsed.ec != std::errc{} || parsed.ptr != localText.data() + localText.size() || !local || local > 0xFFFFFF)
                            throw std::runtime_error("invalid screen base or unsupported profile");
                        // An optional content plugin may not be enabled in this profile.
                        const auto slot = FindLoadedPlugin(*handler, plugin);
                        if (!slot) continue;
                        const auto composed = ScreenFormId::Compose(slot->tier, slot->slot, local);
                        if (!composed) throw std::runtime_error("screen local form ID does not fit its plugin tier");
                        auto* base = RE::TESForm::LookupByID(*composed);
                        if (!base) continue;
                        if (!base->Is(RE::FormType::kACTI)) throw std::runtime_error("screen base is not an activator");
                        auto model = StringUtil::ToLowerAscii(static_cast<RE::TESObjectACTI*>(base)->model.c_str());
                        std::ranges::replace(model, '\\', '/');
                        const auto expected = profile == "display-screen5" ? "setdressing/displayscreens/displayscreen5.nif" :
                            StringUtil::ToLowerAscii(entry.at("model").get<std::string>());
                        if (model != expected || (profile == "full-uv" && (!model.starts_with("osfui/screens/") ||
                            model.find("..") != model.npos || !model.ends_with(".nif"))))
                            throw std::runtime_error("screen base does not use the supported model");
                        if (std::ranges::find(result, base->GetFormID()) == result.end() && result.size() < 512)
                            result.push_back(base->GetFormID());
                    }
                } catch (const std::exception& e) {
                    REX::ERROR("ScreenBindingRuntime: {}: {}", file.path().filename().string(), e.what());
                }
            }
            return result;
        }

        void SetupHook(RE::TESForm* base, RE::TESObjectREFR* ref, RE::NiPointer<RE::NiAVObject>* root, std::uintptr_t context)
        {
            setup.load(std::memory_order_acquire)(base,ref,root,context);
            if (root && *root) {
                try { ScreenBindings::OnSetup(ref,root->get(),cached); }
                catch (const std::exception& e) { REX::ERROR("ScreenBindingRuntime: setup failed: {}",e.what()); }
            }
        }
        void LoadHook(RE::TESForm* base, RE::TESObjectREFR* ref, RE::NiPointer<RE::NiAVObject>* source,
            RE::NiPointer<RE::NiAVObject>* root, bool flag, float scale, void* context)
        {
            struct Restore { RE::NiAVObject* saved; ~Restore() { cached=saved; } } restore{cached};
            cached=source ? source->get() : nullptr;
            load.load(std::memory_order_acquire)(base,ref,source,root,flag,scale,context);
        }
        class SessionSink final : public RE::BSTEventSink<RE::TESFormDeleteEvent>,
            public RE::BSTEventSink<RE::TESFormIDRemapEvent>, public RE::BSTEventSink<RE::SaveLoadEvent>,
            public RE::BSTEventSink<RE::TESLoadGameEvent>
        {
            bool replacing{};
            RE::BSEventNotifyControl ProcessEvent(const RE::TESFormDeleteEvent& e, RE::BSTEventSource<RE::TESFormDeleteEvent>*) override
            { ScreenBindings::Invalidate(e.formID); return RE::BSEventNotifyControl::kContinue; }
            RE::BSEventNotifyControl ProcessEvent(const RE::TESFormIDRemapEvent& e, RE::BSTEventSource<RE::TESFormIDRemapEvent>*) override
            { ScreenBindings::Invalidate(e.oldFormID); ScreenBindings::Invalidate(e.newFormID); return RE::BSEventNotifyControl::kContinue; }
            RE::BSEventNotifyControl ProcessEvent(const RE::SaveLoadEvent& e, RE::BSTEventSource<RE::SaveLoadEvent>*) override
            {
                const auto op=static_cast<unsigned>(e.opType);
                if (op==2 || op==4 || op==6 || op==11) {
                    if (static_cast<unsigned>(e.status)==0) { replacing=true; ScreenBindings::BeginSessionReplacement(); }
                    else if (replacing) { replacing=false; ScreenBindings::EndSessionReplacement(); }
                }
                return RE::BSEventNotifyControl::kContinue;
            }
            RE::BSEventNotifyControl ProcessEvent(const RE::TESLoadGameEvent&, RE::BSTEventSource<RE::TESLoadGameEvent>*) override
            {
                if (!replacing) { ScreenBindings::BeginSessionReplacement(); ScreenBindings::EndSessionReplacement(); }
                return RE::BSEventNotifyControl::kContinue;
            }
        };
    }
    bool Enabled() { return enabled; }
    void Configure(std::vector<std::string> views) { viewIds=std::move(views); }
    void Install()
    {
        if (installed) return;
        REL::Relocation<std::uintptr_t> table{REL::ID(411455)};
        const auto expectedSetup = REL::Relocation<std::uintptr_t>{REL::ID(61019)}.address();
        const auto site = REL::Relocation<std::uintptr_t>{REL::ID(61026)}.address() + 0xBE;
        const auto expectedLoad = REL::Relocation<std::uintptr_t>{REL::ID(61018)}.address();
        std::uintptr_t currentSetup{};
        std::memcpy(&currentSetup, reinterpret_cast<const void*>(table.address() + sizeof(void*) * 0x81), sizeof(currentSetup));
        if (currentSetup != expectedSetup ||
            *reinterpret_cast<const std::uint8_t*>(site) != 0xE8 ||
            REL::ASM::CALL5::TARGET(site) != expectedLoad) {
            REX::ERROR("ScreenBindingRuntime: unexpected appearance hook target; screen binding disabled");
            return;
        }
        // Publish originals before patching so concurrent callers never observe null pointers.
        load.store(reinterpret_cast<LoadModel>(expectedLoad), std::memory_order_release);
        setup.store(reinterpret_cast<Setup>(expectedSetup), std::memory_order_release);
        REL::GetTrampoline().write_call<5>(site, &LoadHook);
        table.write_vfunc(0x81, &SetupHook);
        installed = true;
    }
    void OnDataLoaded()
    {
        if (!installed) return;
        auto* deleted=RE::TESFormDeleteEvent::GetEventSource();
        auto* remapped=RE::TESFormIDRemapEvent::GetEventSource();
        auto* saved=RE::SaveLoadEvent::GetEventSource();
        auto* loaded=RE::TESLoadGameEvent::GetEventSource();
        if (!deleted || !remapped || !saved || !loaded) return;
        auto bases = RegisteredBases();
        if (bases.empty()) return;
        static SessionSink sink;
        deleted->RegisterSink(&sink); remapped->RegisterSink(&sink); saved->RegisterSink(&sink); loaded->RegisterSink(&sink);
        const auto count = bases.size();
        ScreenBindings::Enable(viewIds,std::move(bases));
        enabled=true;
        REX::INFO("ScreenBindingRuntime: enabled {} supported screen bases and {} named views",count,viewIds.size());
    }
}
