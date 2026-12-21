#include "Surfaces/SurfaceService.h"
#include "API/BridgeApi.h"
#include "Core/Paths.h"
#include "Core/Ids.h"
#include "BrowserRetryableFailure.h"

namespace OSFUI
{
    namespace { double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); } }
    void SurfaceService::Configure(const std::vector<ViewManifest>& views)
    {
        std::scoped_lock lock(m_mutex);
        if (!m_entries.empty()) return;
        for (const auto& view : views) if (view.kind == ViewKind::Surface) {
            auto entry = std::make_shared<Entry>(); entry->manifest = view; m_entries.push_back(std::move(entry));
        }
    }
    void SurfaceService::Initialize(MessageBridge& bridge, bool developer, std::function<std::optional<std::string>()> language,
        std::function<void(std::string_view)> resetPage)
    {
        m_bridge = &bridge; m_developerMode = developer; m_language = std::move(language);
        m_resetPage = std::move(resetPage);
    }
    void SurfaceService::RequestBack() { m_backRequested = true; }
    void SurfaceService::VisitViews(API::Surfaces::Visitor visit, void* context) noexcept
    {
        if (!visit) return;
        std::vector<ViewManifest> views;
        { std::scoped_lock lock(m_mutex); for (const auto& e : m_entries) views.push_back(e->manifest); }
        for (const auto& v : views) visit({v.id.c_str(), v.width, v.height}, context);
    }
    bool SurfaceService::RegisterTick(API::Surfaces::Tick tick, void* context) noexcept
    {
        std::scoped_lock lock(m_mutex);
        if (!tick || (m_tick && (m_tick != tick || m_tickContext != context))) return false;
        m_tick = tick; m_tickContext = context; return true;
    }
    std::shared_ptr<SurfaceService::Entry> SurfaceService::Find(API::Surfaces::Handle handle) const
    {
        std::scoped_lock lock(m_mutex);
        const auto it = m_leases.find(handle); return it == m_leases.end() ? nullptr : it->second;
    }
    API::Surfaces::Handle SurfaceService::Acquire(const char* id) noexcept
    {
        if (!id) return 0;
        std::scoped_lock lock(m_mutex);
        if (m_leases.size() >= 4096 || m_next == UINT64_MAX) return 0;
        for (const auto& e : m_entries) if (Ids::EqualsCaseInsensitiveAscii(e->manifest.id, id)) {
            const auto token = m_next++;
            m_leases.emplace(token, e);
            e->lastLease = token;
            ++e->demand;
            return token;
        }
        return 0;
    }
    void SurfaceService::Release(API::Surfaces::Handle handle) noexcept
    {
        std::scoped_lock lock(m_mutex);
        const auto it = m_leases.find(handle);
        if (it == m_leases.end()) return;
        --it->second->demand; m_leases.erase(it);
    }
    API::Surfaces::FrameStatus SurfaceService::CopyFrame(API::Surfaces::Handle handle, ID3D12Resource* output, std::uint64_t destinationGeneration, ID3D12CommandQueue* queue) noexcept
    {
        std::shared_ptr<SurfaceFrames> gpu;
        { std::scoped_lock lock(m_mutex); const auto it = m_leases.find(handle); if (it != m_leases.end()) gpu = it->second->gpu; }
        return gpu ? gpu->Copy(output, destinationGeneration, queue) : API::Surfaces::FrameStatus{};
    }
    bool SurfaceService::IsIdle(API::Surfaces::Handle handle) noexcept
    {
        std::shared_ptr<SurfaceFrames> gpu;
        { std::scoped_lock lock(m_mutex); const auto it = m_leases.find(handle); if (it != m_leases.end()) gpu = it->second->gpu; }
        return !gpu || gpu->Idle();
    }
    void SurfaceService::Navigate(Entry& entry)
    {
        SetLoadStatus(entry, LoadStatus::Loading);
        if (m_resetPage) m_resetPage(entry.manifest.id);
        m_bridge->OnViewCreated(entry.manifest.id);
        API::BridgeApi::Get().SetViewInstantiated(entry.manifest.id, true);
        entry.host->CreateOrNavigateView(entry.manifest);
        entry.host->SetViewHidden(entry.manifest.id, false);
        entry.host->SetPointerInputEnabled(false);
        entry.host->Frames()->SetVisible(true);
    }
    void SurfaceService::Start(const std::shared_ptr<Entry>& entry)
    {
        if (entry->manifest.debugOnly && !m_developerMode) return;
        auto host = std::make_shared<BrowserHostClient>();
        auto profile = StringUtil::ToLowerAscii(entry->manifest.id); std::ranges::replace(profile, '/', '!');
        if (!host->Initialize({.width=entry->manifest.width, .height=entry->manifest.height, .devMode=m_developerMode,
            .resolveLanguage=m_language, .dataDir=Paths::DataDir(), .instanceName="surface-"+profile})) {
            SetLoadStatus(*entry, LoadStatus::Failed); return;
        }
        { std::scoped_lock lock(m_mutex);
          entry->host = std::move(host); entry->gpu = std::make_shared<SurfaceFrames>(entry->host->Frames()); }
        m_instancesChanged = true;
        entry->host->SetWebMessageHandler([this, weak=std::weak_ptr(entry)](std::string_view id, std::string_view json) {
            if (const auto e=weak.lock(); e && e->loadStatus != LoadStatus::Failed && id == e->manifest.id) m_bridge->HandleWebMessage(id, json);
        });
        entry->host->SetLoadHandler([this, weak=std::weak_ptr(entry)](const BrowserHostClient::LoadEvent& event) {
            if (const auto e=weak.lock()) {
                if (event.viewId != e->manifest.id || (!event.failed && !e->recovery.IsAvailable() && !e->recovery.CanAcceptResponse())) return;
                SetLoadStatus(*e, event.failed ? LoadStatus::Failed : LoadStatus::Loaded);
                if (event.failed) { (void)e->recovery.OnFailure(Now(), true); if (InputView() == e->manifest.id) CancelInteraction(); }
                else { e->recovery.OnResponse(Now()); }
            }
        });
        entry->host->SetCursorChangeHandler([this, weak=std::weak_ptr(entry->host)](std::uint32_t id) {
            if (FullscreenActive() && m_cursor && weak.lock() == m_input.load()) m_cursor(id);
        });
        entry->host->SetFailureHandler([this, weak=std::weak_ptr(entry)](const BrowserHostClient::FailureEvent& event) {
            if (const auto e=weak.lock()) {
                SetLoadStatus(*e, LoadStatus::Failed);
                if (osfui::browser::IsRetryableFailure(event.stage, event.errorCode)) (void)e->recovery.OnFailure(Now(), true);
                else (void)e->recovery.OnFailure(Now(), false);
                if (InputView() == e->manifest.id) CancelInteraction();
                REX::ERROR("Surface '{}' failed at {}: {}", e->manifest.id, event.stage, event.description);
            }
        });
        Navigate(*entry);
    }
    void SurfaceService::SyncSession()
    {
        if constexpr (kWorldViewsEnabled) {
            for (const auto& entry : m_entries) if (entry->host) entry->host->SyncSession();
        }
    }
    void SurfaceService::Update(bool dataLoaded)
    {
        // Release cores export no Surfaces API and parse no world views: no tick, no entries.
        if constexpr (!kWorldViewsEnabled) return;
        API::Surfaces::Tick tick; void* context;
        { std::scoped_lock lock(m_mutex); tick=m_tick; context=m_tickContext; }
        if (tick) tick(context, dataLoaded);
        if (!m_bridge) return;
        for (const auto& e : m_entries) {
            if (e->retirement.valid()) {
                if (e->retirement.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
                e->retirement.get();
            }
            std::size_t demand;
            { std::scoped_lock lock(m_mutex); demand=e->demand; }
            if (!demand && e->host) {
                if (InputView() == e->manifest.id) {
                    const bool wasFullscreen = FullscreenActive();
                    FinishInteraction("surface-released");
                    if (wasFullscreen) {
                        // Let Runtime::ReconcileFrameState detach the fullscreen source from
                        // D3D12Compositor before checking GPU idleness and retiring the host.
                        continue;
                    }
                }
                // A render caller can hold a pin before it records its first GPU read.
                // Only retire after an idle check that began with no such callers and
                // during which no new lease could have submitted more work.
                API::Surfaces::Handle lastLease;
                bool exclusive;
                {
                    std::scoped_lock lock(m_mutex);
                    if (e->demand || e->refreshPins) continue;
                    lastLease = e->lastLease;
                    exclusive = !e->gpu || e->gpu.use_count() == 1;
                }
                if ((e->gpu && !e->gpu->Idle()) || !exclusive) continue;
                std::shared_ptr<BrowserHostClient> retired;
                {
                    std::scoped_lock lock(m_mutex);
                    if (e->demand || e->refreshPins || e->lastLease != lastLease) continue;
                    e->gpu.reset();
                    retired = std::move(e->host);
                }
                if (m_resetPage) m_resetPage(e->manifest.id);
                m_bridge->OnViewDestroyed(e->manifest.id);
                API::BridgeApi::Get().SetViewInstantiated(e->manifest.id, false);
                m_instancesChanged = true;
                e->retirement=std::async(std::launch::async, [host=std::move(retired)]() mutable {
                    // Keep ownership until callbacks, pipe threads and profile use
                    // end; a temporary input/cursor reader must not run teardown.
                    host->Shutdown();
                    host.reset();
                });
                SetLoadStatus(*e, LoadStatus::Unloaded); e->recovery.Reset();
                continue;
            }
            if (demand && !e->host && e->loadStatus != LoadStatus::Failed) Start(e);
            if (!e->host) continue;
            e->host->DrainNotifications();
            if (e->host->RestartPending()) {
                e->recovery.DeferResponseWait(Now());
            } else {
                (void)e->recovery.ExpireResponseWait(Now());
                e->recovery.ObserveHealth(Now());
                if (e->recovery.BeginDueAttempt(Now())) {
                    e->host->RestartAfterFailure(); Navigate(*e);
                }
            }
            e->host->Update();
        }
    }
    void SurfaceService::SetLoadStatus(Entry& entry, LoadStatus status)
    {
        if (std::exchange(entry.loadStatus, status) != status) m_catalogChanged = true;
    }
    bool SurfaceService::HasAvailableViews() const
    { return std::ranges::any_of(m_entries, [](const auto& e) { return e->loadStatus == LoadStatus::Loaded; }); }
    const char* SurfaceService::LoadState(std::string_view id) const
    {
        for (const auto& e : m_entries) if (e->manifest.id == id) {
            switch (e->loadStatus) {
            case LoadStatus::Unloaded: return "unloaded";
            case LoadStatus::Loading: return "loading";
            case LoadStatus::Loaded: return "loaded";
            case LoadStatus::Failed: return "failed";
            }
        }
        return "unloaded";
    }
    bool SurfaceService::IsInstantiated(std::string_view id) const
    { return std::ranges::any_of(m_entries, [&](const auto& e) { return e->host && e->manifest.id == id; }); }
    DevViewFiles::RefreshResult SurfaceService::RefreshModFiles(std::string_view mod, bool a_initial)
    {
        // Do not retain host copies on the file worker: retirement's future must
        // represent the actual destructor, before a new host reuses its profile.
        struct RefreshPins
        {
            std::mutex& mutex;
            std::vector<std::shared_ptr<Entry>> entries;
            ~RefreshPins()
            {
                std::scoped_lock lock(mutex);
                for (const auto& entry : entries) --entry->refreshPins;
            }
        } pins{m_mutex, {}};
        try {
            { std::scoped_lock lock(m_mutex);
              for (const auto& e : m_entries)
                  if (e->host && Ids::ModOf(e->manifest.id) == mod) {
                      pins.entries.push_back(e);
                      ++e->refreshPins;
                  } }
            auto result = DevViewFiles::RefreshResult::Unchanged;
            for (const auto& entry : pins.entries) {
                const auto hostResult = entry->host->RefreshModFiles(mod, a_initial);
                if (hostResult == DevViewFiles::RefreshResult::Failed) {
                    result = DevViewFiles::RefreshResult::Failed;
                } else if (hostResult == DevViewFiles::RefreshResult::Refreshed &&
                    result != DevViewFiles::RefreshResult::Failed) {
                    result = DevViewFiles::RefreshResult::Refreshed;
                }
            }
            return result;
        } catch (const std::exception& error) {
            REX::WARN("Surface developer reload could not refresh '{}' ({})", mod, error.what());
            return DevViewFiles::RefreshResult::Failed;
        }
    }
    bool SurfaceService::ReloadMod(std::string_view mod)
    {
        bool reloaded = false;
        for (const auto& e : m_entries) {
            if (!e->host || e->loadStatus == LoadStatus::Failed || Ids::ModOf(e->manifest.id) != mod) continue;
            // Reload invalidates a pending or active request for this document.
            if (m_interaction && m_interaction->view == e->manifest.id) FinishInteraction("view-reloaded");
            Navigate(*e);
            reloaded = true;
        }
        return reloaded;
    }
    bool SurfaceService::Send(std::string_view id, std::string_view json)
    { for (const auto& e : m_entries) if (e->host && e->manifest.id == id) { e->host->SendMessageToWeb(id,json); return true; } return false; }
    API::Surfaces::Interaction SurfaceService::BeginInteraction(API::Surfaces::Handle lease, const API::Surfaces::InteractionOptions& options, API::Surfaces::InteractionCallback callback, void* context) noexcept
    {
        // Runtime tick only (from the registered Tick). One request at a time: callers queue.
        if (m_interaction || !callback) return 0;
        if (options.presentation != API::Surfaces::Presentation::InWorld && options.presentation != API::Surfaces::Presentation::Fullscreen) return 0;
        std::scoped_lock lock(m_mutex);
        const auto it=m_leases.find(lease);
        if (it == m_leases.end() || m_next == UINT64_MAX) return 0;
        const auto token=m_next++;
        m_interaction=Request{token,lease,callback,context,false,it->second->manifest.id,options.presentation};
        m_interactionToken=token; m_neutral=0;
        return token;
    }
    bool SurfaceService::EndInteraction(API::Surfaces::Interaction token) noexcept
    {
        if (!token || m_interactionToken.load() != token) return false;
        m_endRequested=token; return true;
    }
    std::optional<std::string> SurfaceService::InputView() const
    {
        if (!m_interaction || !m_interaction->started) return std::nullopt;
        return m_interaction->view;
    }
    std::optional<std::pair<std::uint32_t, std::uint32_t>> SurfaceService::FullscreenSize() const
    {
        const auto packed=m_fullscreenSize.load();
        if (!packed) return std::nullopt;
        return std::pair{static_cast<std::uint32_t>(packed >> 32), static_cast<std::uint32_t>(packed)};
    }
    std::shared_ptr<SurfaceFrames> SurfaceService::FullscreenFrames() const
    {
        // Frames are set only while a fullscreen interaction is started, on this same tick thread.
        if (!FullscreenActive()) return nullptr;
        std::scoped_lock lock(m_mutex);
        return m_fullscreenFrames;
    }
    void SurfaceService::FinishInteraction(const char* reason)
    {
        auto previous=m_input.exchange(nullptr);
        if (previous) previous->SetInputFocus(false);
        if (m_fullscreenSize.exchange(0) && previous) previous->SetPointerInputEnabled(false);
        { std::scoped_lock lock(m_mutex); m_fullscreenFrames.reset(); }
        m_interactionToken=0; m_neutral=0;
        if (auto request=std::exchange(m_interaction, {})) {
            if (m_bridge && request->started)
                m_bridge->Emit(request->view,"ui.interaction",nlohmann::json{{"active",false},{"reason",reason}});
            request->callback(request->token,request->started ? API::Surfaces::Phase::Ended : API::Surfaces::Phase::Rejected,reason,request->context);
        }
    }
    bool SurfaceService::WantsInteraction() const
    { return m_interactionToken.load() != 0; }
    void SurfaceService::UpdateInteraction(bool allowed, bool neutral, bool fullscreenAvailable, const std::function<bool()>& admit)
    {
        if (!m_interaction) return;
        // End/cancel name the token current at that event, so a stale one is
        // discarded here and idle focus changes cannot poison a later request.
        const auto token=m_interaction->token;
        const bool ended=m_endRequested.exchange(0) == token;
        const bool cancelled=m_cancelRequested.exchange(0) == token;
        const bool back=m_backRequested.exchange(false) && m_interaction->started;
        if (ended) { FinishInteraction("ended"); return; }
        if (!allowed || cancelled || back) { FinishInteraction("focus-or-menu"); return; }
        const auto e=Find(m_interaction->lease);
        if (!e || e->loadStatus == LoadStatus::Failed) { FinishInteraction("surface-unavailable"); return; }
        if (m_interaction->started) {
            if (e->loadStatus != LoadStatus::Loaded || !e->gpu || !e->gpu->Ready())
                FinishInteraction("surface-unavailable");
            return;
        }
        const bool fullscreen=m_interaction->presentation == API::Surfaces::Presentation::Fullscreen;
        if (fullscreen && !e->manifest.fullscreen) { FinishInteraction("fullscreen-unsupported"); return; }
        if (fullscreen && !fullscreenAvailable) { FinishInteraction("fullscreen-unavailable"); return; }
        if (e->loadStatus != LoadStatus::Loaded || !e->host || !e->gpu || !e->gpu->Ready()) return;
        if (!neutral) { m_neutral=0; return; }
        if (++m_neutral < 2) return;
        if (!admit()) { FinishInteraction("input-unavailable"); return; }
        e->host->SetInputTargetView(e->manifest.id);
        if (m_interaction->presentation == API::Surfaces::Presentation::Fullscreen) {
            e->host->SetPointerInputEnabled(true);
            { std::scoped_lock lock(m_mutex); m_fullscreenFrames=e->gpu; }
            m_fullscreenSize=(static_cast<std::uint64_t>(e->manifest.width) << 32) | e->manifest.height;
        }
        m_input.store(e->host);
        m_interaction->started=true;
        m_bridge->Emit(e->manifest.id,"ui.interaction",nlohmann::json{{"active",true}});
        m_interaction->callback(m_interaction->token,API::Surfaces::Phase::Started,"requested",m_interaction->context);
    }
}
