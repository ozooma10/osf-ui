#include "World/ScreenBindings.h"
#include "World/ScreenMaterial.h"
#include "World/WorldAssets.h"
#include "RE/N/NiNode.h"
#include "REX/FModule.h"
#include <atomic>
#include <unordered_map>
#include <unordered_set>

namespace OSFUI::ScreenBindings
{
    namespace
    {
        struct Binding
        {
            std::uint32_t token{}, original{}, applied{}, appliedToken{}, base{};
            // Diagnostic identity only. Never dereference these saved addresses.
            std::uintptr_t reference{}, root{};
            std::string view;
            bool privateGeometry{}, refresh{}, appliedFullUV{};
        };
        std::mutex mutex;
        std::unordered_map<std::uint32_t, Binding> bindings;
        std::unordered_map<std::string, std::size_t> viewIndices;
        std::vector<std::uint32_t> counts;
        std::atomic<std::uint64_t> demandRevision{};
        std::uint32_t nextToken{1};
        bool enabled{};
        bool replacingSession{};
        std::unordered_set<std::uint32_t> bases;

        void RemoveDemand(const Binding& binding)
        {
            if (!binding.token) return;
            const auto view = viewIndices.find(binding.view);
            if (view != viewIndices.end()) --counts[view->second];
        }

        bool Admitted(RE::TESObjectREFR* ref)
        {
            if (!ref || ref->IsDeleted() || !ref->data.objectReference) return false;
            const auto base=ref->data.objectReference->GetFormID();
            return bases.contains(base) && ref->data.objectReference->Is(RE::FormType::kACTI);
        }

        // Run with mutex held. Retires every token; keeps only bindings whose original material must be restored.
        void RetireTokens()
        {
            std::ranges::fill(counts, 0u);
            ++demandRevision;
            for (auto it=bindings.begin();it!=bindings.end();) {
                if (!it->second.applied) { it=bindings.erase(it); continue; }
                auto& binding=it++->second;
                binding.token=0;
                binding.view.clear();
                binding.refresh=true;
            }
        }

        bool Nodes(RE::NiAVObject* object, std::vector<std::uintptr_t>& nodes, unsigned depth = 0)
        {
            if (!object || depth > 16 || nodes.size() >= 128) return false;
            nodes.push_back(reinterpret_cast<std::uintptr_t>(object));
            if (auto* node=object->GetAsNiNode()) {
                if (node->childrenSize > node->childrenMaxSize || node->childrenSize > 128 || (node->childrenSize && !node->children)) return false;
                for (std::uint16_t i=0;i<node->childrenSize;++i)
                    if (node->children[i] && !Nodes(node->children[i],nodes,depth+1)) return false;
            }
            return true;
        }
    }

    void Enable(std::vector<std::string> a_views, std::vector<std::uint32_t> a_bases)
    {
        std::lock_guard lock(mutex);
        viewIndices.clear();
        counts.assign(a_views.size(), 0);
        for (std::size_t i = 0; i < a_views.size(); ++i)
            viewIndices.emplace(std::move(a_views[i]), i);
        for (const auto& [_, binding] : bindings) {
            const auto view = viewIndices.find(binding.view);
            if (binding.token && view != viewIndices.end()) ++counts[view->second];
        }
        ++demandRevision;
        enabled = ScreenMaterial::Supported();
        bases = {a_bases.begin(), a_bases.end()};
    }

    std::uint32_t Bind(std::uint32_t a_ref, std::string_view a_view)
    {
        std::lock_guard lock(mutex);
        if (!enabled || replacingSession || !a_ref || nextToken >= 0x7FFFFFFF) return 0;
        const auto view = viewIndices.find(std::string(a_view));
        const auto found = bindings.find(a_ref);
        if (view == viewIndices.end() || found == bindings.end() ||
            !found->second.privateGeometry || !found->second.original) return 0;
        auto& binding=found->second;
        if (binding.token && binding.view == a_view) return binding.token;
        auto nextView = view->first;
        RemoveDemand(binding);
        binding.token=nextToken++;
        binding.view=std::move(nextView);
        ++counts[view->second];
        ++demandRevision;
        binding.refresh=true;
        REX::INFO("ScreenBindings: bound reference {} token {} view '{}'",a_ref,binding.token,binding.view);
        return binding.token;
    }

    bool Unbind(std::uint32_t a_token)
    {
        if (!a_token) return false;
        std::lock_guard lock(mutex);
        for (auto& [ref,binding] : bindings) {
            if (binding.token != a_token) continue;
            RemoveDemand(binding);
            ++demandRevision;
            binding.token=0;
            binding.view.clear();
            binding.refresh=true;
            REX::INFO("ScreenBindings: unbound reference {} token {}",ref,a_token);
            return true;
        }
        return false;
    }

    void Reset()
    {
        std::lock_guard lock(mutex);
        RetireTokens();
        // Never reuse tokens, including across save replacement.
    }

    void Invalidate(std::uint32_t a_ref)
    {
        std::lock_guard lock(mutex);
        if (const auto it=bindings.find(a_ref); it!=bindings.end()) {
            REX::INFO("ScreenBindings: invalidated reference {} token {}", a_ref, it->second.token);
            if (it->second.token) {
                RemoveDemand(it->second);
                ++demandRevision;
            }
            bindings.erase(it);
        }
    }

    void BeginSessionReplacement()
    {
        // The caller receives SaveLoadEvent BEGIN before world teardown.
        std::lock_guard lock(mutex);
        replacingSession=true;
        RetireTokens();
        // Retain only scalar restoration metadata for a scene the loader reuses.
        // A new model-load callback discards it before capturing its original.
    }

    void EndSessionReplacement()
    {
        std::lock_guard lock(mutex);
        replacingSession=false;
        for (auto& [id,binding]:bindings) binding.refresh=true;
    }

    void CopyDemandIfChanged(std::uint64_t& revision, std::vector<std::uint32_t>& snapshot)
    {
        if (revision == demandRevision.load(std::memory_order_acquire)) return;
        std::lock_guard lock(mutex);
        snapshot = counts;
        revision = demandRevision.load(std::memory_order_relaxed);
    }

    std::optional<Selection> Resolve(std::uint32_t a_token)
    {
        std::lock_guard lock(mutex);
        if (!a_token || replacingSession) return std::nullopt;
        for (const auto& [ref, binding] : bindings) {
            if (binding.token == a_token)
                return Selection{ref, binding.view,
                    binding.privateGeometry && binding.applied && binding.appliedToken == a_token && !binding.refresh};
        }
        return std::nullopt;
    }

    void OnSetup(RE::TESObjectREFR* a_ref, RE::NiAVObject* a_root, RE::NiAVObject* a_cachedSource)
    {
        std::lock_guard lock(mutex);
        if (!enabled || !Admitted(a_ref) || !a_root) return;
        const auto id=a_ref->GetFormID();
        if (!bindings.contains(id) && bindings.size() >= 4096) return;
        auto& binding=bindings[id];
        const auto reference=reinterpret_cast<std::uintptr_t>(a_ref);
        const auto root=reinterpret_cast<std::uintptr_t>(a_root);
        // Logical identity survives reconstruction; scene evidence does not.
        // The load callback is also a boundary when the allocator reuses addresses.
        if (a_cachedSource || reference!=binding.reference || root!=binding.root) {
            binding.original=0;
            binding.applied=0;
            binding.privateGeometry=false;
        }
        binding.reference=reference;
        binding.base=a_ref->data.objectReference->GetFormID();
        const auto current=ScreenMaterial::Current(a_root);
        if (a_cachedSource) {
            std::vector<std::uintptr_t> source, target;
            binding.privateGeometry=Nodes(a_cachedSource,source) && Nodes(a_root,target) &&
                std::ranges::none_of(target,[&](auto address){return std::ranges::find(source,address)!=source.end();});
        } else if (root != binding.root) {
            binding.privateGeometry=false;
        }
        // The loader exposes the private graph before material loading finishes.
        // Keep that graph proof so its following appearance refresh can capture
        // the original ID, but never bind while the ID is unavailable.
        if (!current) {
            binding.root=root;
            // Keep the old applied ID solely for restoration if this same
            // graph's material returns after an unbind, but revoke readiness.
            binding.appliedToken=0;
            return;
        }
        if (!binding.original || (current != binding.applied && current != binding.original)) {
            binding.original=current;
            binding.applied=0;
        }
        binding.root=root;
        if (!binding.privateGeometry) return;
        if (!binding.view.empty()) {
            const bool fullUV=ScreenMaterial::FullUV(a_root);
            // Appearance callbacks can repeat without changing this material.
            // A new token, geometry proof, material ID, or UV variant still
            // performs the normal lookup and setter.
            if (binding.applied && current==binding.applied && binding.appliedToken==binding.token &&
                binding.appliedFullUV==fullUV) return;
            // The old material may still need restoration if the new variant is missing.
            // Revoke input until the setter confirms the selected material on this graph.
            binding.appliedToken=0;
            if (ScreenMaterial::Apply(a_root,WorldAssets::ScreenMaterialPath(binding.view,fullUV))) {
                binding.applied=ScreenMaterial::Current(a_root);
                binding.appliedToken=binding.token;
                binding.appliedFullUV=fullUV;
            }
        } else if (binding.applied && current == binding.applied) {
            if (ScreenMaterial::ApplyID(a_root,binding.original)) binding.applied=0;
        }
    }

    // Only from the NativeMainThreadQueue task, so always on the engine main thread.
    void Tick()
    {
        auto* ui=RE::UI::GetSingleton();
        if (!ui) return;
        // Interned once instead of two string-table lookups per frame. Deliberately leaked:
        // releasing them during static destruction would touch the engine's string table.
        static const auto* const mainMenuName=new RE::BSFixedString("MainMenu");
        static const auto* const loadingMenuName=new RE::BSFixedString("LoadingMenu");
        static bool wasMainMenu{};
        const bool mainMenu=ui->IsMenuOpen(*mainMenuName);
        if (mainMenu && !wasMainMenu) Reset();
        wasMainMenu=mainMenu;
        if (mainMenu || ui->IsMenuOpen(*loadingMenuName)) return;
        std::vector<std::uint32_t> refs;
        {
            std::lock_guard lock(mutex);
            if (replacingSession) return;
            for (auto& [ref,binding]:bindings) if (binding.refresh) refs.push_back(ref);
        }
        using Enqueue=void (*)(RE::TESObjectREFR**);
        REL::Relocation<Enqueue> enqueue{REL::ID(38129)};
        if (enqueue.address()!=REX::FModule::GetExecutingModule().GetBaseAddress()+0x35ABA0) return;
        for (const auto id:refs) {
            auto* ref=RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
            // Absence during cell unload is not deletion. Keep the selection.
            if (!ref) {
                std::lock_guard lock(mutex);
                const auto it=bindings.find(id);
                // An absent scene has nothing left to restore after reset/unbind.
                if (it!=bindings.end() && !it->second.token) bindings.erase(it);
                continue;
            }
            {
                std::lock_guard lock(mutex);
                const auto it=bindings.find(id);
                if (replacingSession || it==bindings.end()) continue;
                if (!Admitted(ref)) {
                    if (it->second.token) {
                        RemoveDemand(it->second);
                        ++demandRevision;
                    }
                    bindings.erase(it);
                    continue;
                }
                it->second.refresh=false;
            }
            enqueue(&ref);
        }
    }

}
