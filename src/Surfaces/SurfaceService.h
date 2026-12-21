#pragma once
#include "OSFUI_Surfaces.h"
#include "Render/BrowserHostClient.h"
#include "Render/BrowserHostRecovery.h"
#include "Surfaces/SurfaceFrames.h"
#include "Bridge/MessageBridge.h"
#include "Views/ViewManifest.h"
#include <future>
#include <mutex>

namespace OSFUI
{
    class SurfaceService final : public API::Surfaces::IService
    {
    public:
        void Configure(const std::vector<ViewManifest>&);
        void Initialize(MessageBridge&, bool developerMode, std::function<std::optional<std::string>()> language,
            std::function<void(std::string_view)> resetPage);
        void SyncSession();
        void Update(bool dataLoaded);
        bool WantsInteraction() const;
        // fullscreenAvailable: the overlay compositor can draw a fullscreen surface.
        void UpdateInteraction(bool allowed, bool neutral, bool fullscreenAvailable, const std::function<bool()>& admit);
        // Thread-safe; cancels only the interaction pending or active at this call.
        void CancelInteraction() { m_cancelRequested = m_interactionToken.load(); }
        void RequestBack(); // WndProc-safe; dispatched on the runtime tick.
        void FinishInteraction(const char* reason);
        // Release cores have no world views, so no surface can take input or go fullscreen.
        // The constant lets callers' surface branches, including the WndProc's, compile out.
        std::shared_ptr<BrowserHostClient> InputRenderer() const
        {
            if constexpr (!kWorldViewsEnabled) return nullptr;
            else return m_input.load();
        }
        std::optional<std::string> InputView() const;
        // Started Fullscreen interaction, if any. Size is the surface's pixel size (WndProc-safe).
        bool FullscreenActive() const
        {
            if constexpr (!kWorldViewsEnabled) return false;
            else return m_fullscreenSize.load() != 0;
        }
        std::optional<std::pair<std::uint32_t, std::uint32_t>> FullscreenSize() const;
        std::shared_ptr<SurfaceFrames> FullscreenFrames() const;
        // Receives cursor shapes from the fullscreen surface's browser.
        void SetCursorHandler(std::function<void(std::uint32_t)> handler) { m_cursor = std::move(handler); }
        bool IsInstantiated(std::string_view) const;
        bool TakeInstancesChanged() { return std::exchange(m_instancesChanged, false); }
        bool CatalogChanged() const { return m_catalogChanged; }
        bool TakeCatalogChanged() { return std::exchange(m_catalogChanged, false); }
        // File worker: pin entry ownership while refreshing its isolated mirror.
        DevViewFiles::RefreshResult RefreshModFiles(std::string_view, bool a_initial = false);
        // Runtime tick: navigate only the surface documents whose files were refreshed.
        bool ReloadMod(std::string_view);
        bool HasAvailableViews() const;
        const char* LoadState(std::string_view) const;
        bool Send(std::string_view, std::string_view);

        void VisitViews(API::Surfaces::Visitor, void*) noexcept override;
        bool RegisterTick(API::Surfaces::Tick, void*) noexcept override;
        API::Surfaces::Handle Acquire(const char*) noexcept override;
        void Release(API::Surfaces::Handle) noexcept override;
        API::Surfaces::FrameStatus CopyFrame(API::Surfaces::Handle, ID3D12Resource*, std::uint64_t destinationGeneration, ID3D12CommandQueue*) noexcept override;
        bool IsIdle(API::Surfaces::Handle) noexcept override;
        API::Surfaces::Interaction BeginInteraction(API::Surfaces::Handle, const API::Surfaces::InteractionOptions&, API::Surfaces::InteractionCallback, void*) noexcept override;
        bool EndInteraction(API::Surfaces::Interaction) noexcept override;
    private:
        enum class LoadStatus { Unloaded, Loading, Loaded, Failed };
        struct Entry
        {
            ViewManifest manifest;
            std::shared_ptr<BrowserHostClient> host;
            std::shared_ptr<SurfaceFrames> gpu;
            std::future<void> retirement;
            BrowserHostRecovery recovery;
            std::size_t demand{};
            API::Surfaces::Handle lastLease{}; // m_mutex; detects acquire/release during a GPU idle check
            std::size_t refreshPins{}; // m_mutex; retirement waits for mirror workers
            LoadStatus loadStatus{LoadStatus::Unloaded};
        };
        struct Request
        {
            API::Surfaces::Interaction token{};
            API::Surfaces::Handle lease{};
            API::Surfaces::InteractionCallback callback{};
            void* context{};
            bool started{};
            std::string view;
            API::Surfaces::Presentation presentation{};
        };
        std::shared_ptr<Entry> Find(API::Surfaces::Handle) const;
        void Start(const std::shared_ptr<Entry>&);
        void Navigate(Entry&);
        void SetLoadStatus(Entry&, LoadStatus);
        mutable std::mutex m_mutex;
        std::vector<std::shared_ptr<Entry>> m_entries;
        std::unordered_map<API::Surfaces::Handle, std::shared_ptr<Entry>> m_leases;
        std::uint64_t m_next{1};
        API::Surfaces::Tick m_tick{};
        void* m_tickContext{};
        std::optional<Request> m_interaction; // the one pending or active request; runtime tick only
        std::atomic<std::uint64_t> m_interactionToken{};
        std::atomic<std::uint64_t> m_endRequested{}; // EndInteraction of the current token, applied on the tick
        std::atomic<std::uint64_t> m_cancelRequested{}; // CancelInteraction of the current token, applied on the tick
        std::atomic<std::shared_ptr<BrowserHostClient>> m_input;
        std::atomic<std::uint64_t> m_fullscreenSize{}; // width << 32 | height while fullscreen
        std::shared_ptr<SurfaceFrames> m_fullscreenFrames; // m_mutex
        std::function<void(std::uint32_t)> m_cursor;
        std::atomic_bool m_backRequested{};
        unsigned m_neutral{};
        MessageBridge* m_bridge{};
        bool m_developerMode{};
        bool m_instancesChanged{}; // runtime tick only
        bool m_catalogChanged{};
        std::function<std::optional<std::string>()> m_language;
        std::function<void(std::string_view)> m_resetPage;
    };
}
