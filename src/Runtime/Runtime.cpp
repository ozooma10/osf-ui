#include "Compat/V1/PapyrusAdapter.h"
#include "Runtime/Runtime.h"

#include "API/BridgeApi.h"
#include "Compat/V1/LegacyBridge.h"
#include "Compat/V1/LegacyViews.h"
#include "API/PapyrusApi.h"
#include "Core/Log.h"
#include "Input/HardwareCursor.h"
#include "Input/MenuEventSink.h"
#include "Core/Paths.h"
#include "Render/BrowserHostClient.h"
#include "Render/SharedFrameConsumer.h"
#include "BrowserRetryableFailure.h"
#include "Core/EngineGraphics.h"
#include "Core/Version.h"
#if defined(OSFUI_GAME_SKYRIM)
#	include "Skyrim/Prisma/PrismaCompatService.h"
#endif

namespace OSFUI
{
	namespace
	{
		bool GameGraphicsHealthy()
		{
			return IsEngineGraphicsHealthy();
		}
	}

	Runtime& Runtime::Get()
	{
		static Runtime* const instance = new Runtime;
		return *instance;
	}

	void Runtime::LoadStartupContent()
	{
		m_views.DiscoverAll(Paths::ViewsDir());
		Compat::V1::DiscoverViews(m_views);

		std::vector<std::string> discoveredViewIds;
		discoveredViewIds.reserve(m_views.All().size());

		for (const auto& manifest : m_views.All()) {
			discoveredViewIds.push_back(manifest.id);
		}

		API::BridgeApi::Get().SetViewCatalog(discoveredViewIds);
		m_surfaces.Configure(m_views.All());
	}

	bool Runtime::InitializeRenderer()
	{
        auto renderer = std::make_unique<BrowserHostClient>();

		const auto initialWidth = kDefaultViewWidth;
		const auto initialHeight = kDefaultViewHeight;

		m_pointerInput.Initialize({ initialWidth, initialHeight });

		BrowserHostConfig rendererConfig{
			.width = initialWidth,
			.height = initialHeight,
			.devMode = m_developerMode,
			.resolveLanguage = [this] { return m_osfSettings.Language(); },
			.dataDir = Paths::DataDir(),
		};

		if (!renderer->Initialize(rendererConfig)) {
			REX::ERROR("Runtime: browser renderer failed to initialize");
			return false;
		}

		m_renderer = std::move(renderer);
		return true;
	}

	void Runtime::WireRendererLifecycleCallbacks()
	{
		m_renderer->SetLoadHandler([this](const BrowserHostClient::LoadEvent& a_e) {
			OnViewLoad(a_e.viewId, a_e.failed, a_e.url, a_e.description, a_e.errorCode);
		});

		m_renderer->SetFailureHandler([this](const BrowserHostClient::FailureEvent& a_e) {
			OnRendererFailure(a_e);
		});

		m_renderer->SetCursorChangeHandler([](std::uint32_t a_id) {
			HardwareCursor::SetSystemCursorId(a_id);
		});
	}

	void Runtime::InitializeCompositor()
	{
		m_compositor = std::make_unique<OverlayCompositor>(m_renderer->Frames());
	}

	void Runtime::InitializeBridge()
	{
		if (m_bridge) return;
		auto bridge = std::make_unique<MessageBridge>([this](std::string_view a_viewId, std::string_view a_json) {
			if (m_surfaces.Send(a_viewId, a_json)) return;
			if (m_renderer) {
				m_renderer->SendMessageToWeb(a_viewId, a_json);
			}
		});
		
		bridge->SetHelloHook([this](std::string_view a_viewId) { OnViewGreeted(a_viewId); });

		bridge->SetProtocolFaultSink([this](std::string_view a_viewId, std::string_view a_code, std::string_view a_message, const nlohmann::json& a_detail, bool a_viewFault) {
			OnProtocolFault(a_viewId, a_code, a_message, a_detail, a_viewFault);
		});

		RegisterPlatformEndpoints(*bridge);
		m_bridge = std::move(bridge);
		API::BridgeApi::Get().AttachBridge(*m_bridge);
	}

    void Runtime::InitializeStartupViews()
    {
		std::size_t queued = 0;
		for (const auto& manifest : m_views.All()) {
			if (!HudAutoStartEligible(manifest)) {
				continue;
			}
			EnqueueOpenView(manifest.id);
			++queued;
		}
		REX::INFO("Runtime: queued {} manifest-selected HUD view(s) for startup", queued);
    }

    bool Runtime::Initialize()
	{
		m_browserHostRecovery.Reset();

		Paths::Initialize();
#if defined(OSFUI_GAME_SKYRIM)
		if (!m_osfSettings.Initialize()) return false;
		Skyrim::PrismaCompatService::Get().SetEnabled(m_osfSettings.PrismaCompatEnabled());
#endif
		LoadStartupContent();
		InitializeBridge();

#if !defined(OSFUI_GAME_SKYRIM)
		REX::INFO("Runtime: add-on loaded; waiting for SFSE kPostLoad before acquiring OSF Settings");
#endif
		return true;
	}

	void Runtime::OnPostLoad()
	{
#if !defined(OSFUI_GAME_SKYRIM)
		if (!m_osfSettings.Initialize()) {
			REX::ERROR("Runtime: OSF Settings dependency unavailable or ABI-incompatible; OSF UI remains inert");
			return;
		}
#endif
		m_developerMode = m_osfSettings.DeveloperMode();
		Compat::V1::Initialize();
		Log::SetDebugLogging(m_developerMode);
		m_osfSettings.RegisterLaunchers(m_views.All());
		if (!InitializeWebRuntime()) {
			REX::ERROR("Runtime: web runtime preparation failed; views are unavailable this session");
			return;
		}
		InitializeStartupViews();

		REX::INFO("Runtime: add-on prepared; browser host will start on view demand once language is ready");
	}

	bool Runtime::InitializeWebRuntime()
	{
		if (!InitializeRenderer()) {
			m_osfSettings.ReportFailure("startup.renderer", "webview.renderer-init", "OSF UI browser renderer failed to initialize; check the installed edition and its complete browser payload");
			return false;
		}
		m_surfaces.Initialize(*m_bridge, m_developerMode, [this] { return m_osfSettings.Language(); },
			[this](std::string_view view) { m_viewInputGrants.ResetPage(view); });
		m_surfaces.SetCursorHandler([](std::uint32_t a_id) { HardwareCursor::SetSystemCursorId(a_id); });
		WireRendererLifecycleCallbacks();
		InitializeCompositor();
		m_renderer->SetWebMessageHandler([this](std::string_view a_viewId, std::string_view a_json) {
#if defined(OSFUI_GAME_SKYRIM)
			if (Skyrim::PrismaCompatService::Get().HandleWebMessage(a_viewId, a_json)) return;
#endif
			if (m_bridge) m_bridge->HandleWebMessage(a_viewId, a_json);
		});
		m_renderer->SetBackHandler([](std::string_view a_viewId, std::uint64_t a_epoch) {
			API::BridgeApi::Get().ViewRequests().EnqueueBackUnhandled(std::string(a_viewId), a_epoch);
		});
		if (m_developerMode && !m_devViewReload) {
			m_devViewReload = std::make_unique<DevViewReloadWorker>(Paths::ViewsDir(),
				[this](std::string_view a_mod, bool a_initial) {
					const auto overlay = m_renderer
						? m_renderer->RefreshModFiles(a_mod, a_initial)
						: DevViewFiles::RefreshResult::Unchanged;
					const auto surfaces = m_surfaces.RefreshModFiles(a_mod, a_initial);
					if (overlay == DevViewFiles::RefreshResult::Failed ||
						surfaces == DevViewFiles::RefreshResult::Failed) {
						return DevViewFiles::RefreshResult::Failed;
					}
					if (overlay == DevViewFiles::RefreshResult::Refreshed ||
						surfaces == DevViewFiles::RefreshResult::Refreshed) {
						return DevViewFiles::RefreshResult::Refreshed;
					}
					return DevViewFiles::RefreshResult::Unchanged;
				});
			RefreshInstantiatedViews();
		}
		m_osfSettings.ClearFailure("startup.renderer");
		REX::INFO("Runtime: web runtime prepared without launching the browser host");
		return true;
	}

	void Runtime::OnPostPostDataLoad()
	{
		m_engineIntegrationPending.store(true, std::memory_order_release);
	}

	void Runtime::InitializeEngineIntegration()
	{
		REX::DEBUG("Runtime: consuming kPostPostDataLoad work on the post-menu-advance runtime tick");
		if (m_renderer) m_renderer->PrepareViewFiles();
		API::Papyrus::Install();
		m_dataLoaded = true;
		if (!m_inputCapture.Initialize()) {
			m_osfSettings.ReportFailure("startup.input", "input.unavailable", "Game UI input integration failed");
		}
	}

	void Runtime::EnqueuePresentationRequest(ViewPresentationRequest a_req)
	{
		API::BridgeApi::Get().ViewRequests().Enqueue(a_req);
	}

	void Runtime::EnqueueOpenView(std::string a_viewId)
	{
		API::BridgeApi::Get().ViewRequests().EnqueueView(std::move(a_viewId), true);
	}

	void Runtime::EnqueueCloseView(std::string a_viewId)
	{
		API::BridgeApi::Get().ViewRequests().EnqueueView(std::move(a_viewId), false);
	}

	void Runtime::EnqueueRelativePointerCapture(std::string a_viewId, bool a_active)
	{
		API::BridgeApi::Get().ViewRequests().EnqueueRelativePointer(std::move(a_viewId), a_active);
	}


	void Runtime::ApplyPresentationRequests(const std::vector<ViewRequestQueue::Operation>& a_requests)
	{
		for (const auto& operation : a_requests) {
			if (const auto* pointer = std::get_if<ViewRequestQueue::RelativePointerRequest>(&operation)) {
				if (pointer->session != GameSession::Current()) continue;
				// Apply earlier open/close requests before changing pointer capture.
				CommitPresentation();
				ApplyRelativePointerRequest(*pointer);
				continue;
			}
			if (const auto* view = std::get_if<ViewRequestQueue::ViewRequest>(&operation)) {
				if (view->session != GameSession::Current()) {
					// Startup HUD requests can precede VM construction.
					const auto* manifest = m_views.Find(view->view);
					if (!manifest || manifest->kind != ViewKind::Hud) continue;
				}
				if (view->open) {
					if (view->requestId) OpenPreparedMenu(view->view, view->requestId);
					else PrepareViewOpen(view->view);
				} else {
					FailPendingOpen("The interface was closed.", view->view);
					if (m_bridge) Compat::V1::Papyrus::CloseView(*m_bridge, view->view);
					m_viewOpens.CancelHud(view->view);
					m_presentation.Close(view->view);
				}
				continue;
			}
			if (const auto* launch = std::get_if<ViewRequestQueue::LauncherRequest>(&operation)) {
				if (launch->session != GameSession::Current() ||
					!PrepareViewOpen(launch->view, "for launcher open", launch->requestId)) {
					m_osfSettings.CompleteLaunch(launch->requestId, false, "The interface cannot open right now.");
				}
				continue;
			}
			if (const auto* back = std::get_if<ViewRequestQueue::BackUnhandled>(&operation)) {
				if (back->session != GameSession::Current()) continue;
				CommitPresentation();
				const auto active = m_presentation.ActiveMenu();
				if (m_viewOpens.PendingMenu() || !active || *active != back->view || !m_renderer ||
					!m_renderer->IsCurrentInputPresentation(back->view, back->presentationEpoch)) continue;
				if (const auto target = m_viewInputGrants.BackTargetFor(*active)) {
					PrepareViewOpen(*target, "for native back navigation");
				} else if (m_viewInputGrants.OwnsBackAction(*active)) {
					constexpr std::uint32_t kVkEscape = 0x1B;
					m_renderer->InjectKeyEvent(kVkEscape, true);
					m_renderer->InjectKeyEvent(kVkEscape, false);
				} else {
					m_presentation.CloseActiveMenu();
				}
				continue;
			}
			switch (std::get<ViewPresentationRequest>(operation)) {
			case ViewPresentationRequest::Back: {
				const auto active = m_presentation.ActiveMenu();
				if (m_viewOpens.PendingMenu()) {
					FailPendingOpen("The interface was closed.");
				} else if (active) {
					// Both keyboard Escape and controller Back take this path.
					CommitPresentation();
					if (m_renderer && m_presentation.ActiveMenu() == active) m_renderer->RequestBack(*active);
				}
				break;
			}
			}
		}
	}

	void Runtime::ApplyRelativePointerRequest(const ViewRequestQueue::RelativePointerRequest& a_request)
	{
		if (!a_request.active) {
			m_relativePointer.End(a_request.view);
			return;
		}

		const auto active = m_presentation.ActiveMenu();
		if (!IsInputCaptured() || !active || *active != a_request.view || !m_presentation.IsOpen(a_request.view)) {
			if (m_bridge) {
				m_bridge->ReportProtocolFault(a_request.view, "pointer-capture-forbidden",
					"only the visible input-owning menu can capture relative pointer input");
			}
			return;
		}
		if (!m_relativePointer.Begin(a_request.view) && m_bridge) {
			m_bridge->ReportProtocolFault(a_request.view, "pointer-capture-unavailable",
				"the native owner did not register a relative pointer handler", {}, false);
		}
	}

	bool Runtime::PrepareViewOpen(std::string_view a_id, std::string_view a_reason, std::uint64_t a_requestId)
	{
		const auto* manifest = m_views.Find(a_id);
		if (!manifest) {
			REX::WARN("Runtime: cannot open '{}' — no discovered view has that id", a_id);
			m_osfSettings.ReportFailure("view." + std::string(a_id), "view.not-found", "The requested OSF UI view is not installed", { { "view", a_id } });
			return false;
		}
		a_id = manifest->id;
		if (manifest->kind == ViewKind::Surface) return false;
		if (a_requestId && (manifest->kind != ViewKind::Menu || m_presentation.Suspended())) return false;
		if (manifest->kind == ViewKind::Menu && MenuEventSink::TransitionOpen()) return false;
		if (!m_compositor) {
			REX::WARN("Runtime: cannot open '{}' — web runtime preparation failed", a_id);
			return false;
		}
		if (!m_browserHostRecovery.IsAvailable()) {
			if (m_browserHostRecovery.RequestManualRetry(m_nowSeconds)) {
				REX::INFO("Runtime: open of '{}' requested a fresh browser-host recovery cycle; the overlay remains closed until the replacement reaches its reveal gate", a_id);
			} else if (m_browserHostRecovery.PhaseValue() ==
				BrowserHostRecovery::Phase::Waiting ||
				m_browserHostRecovery.PhaseValue() ==
				BrowserHostRecovery::Phase::AwaitingResponse) {
				REX::WARN("Runtime: cannot open '{}' yet - the browser host is recovering", a_id);
			} else {
				REX::WARN("Runtime: cannot open '{}' - the web renderer needs a game restart or the repair described in the log", a_id);
			}
			return false;
		}
		const bool requiresCaptureIntegration = manifest->kind == ViewKind::Menu && manifest->capturesInput;
		if (requiresCaptureIntegration && m_inputCapture.IntegrationAttempted() &&
			!m_inputCapture.IntegrationAvailable()) {
			REX::WARN("Runtime: cannot open '{}' — required input integration is unavailable", a_id);
			m_osfSettings.ReportFailure("view." + std::string(a_id), "view.input-unavailable", "The view requires web input, but input integration is unavailable", { { "view", a_id } });
			return false;
		}
		if (!a_requestId && m_viewOpens.Contains(a_id)) {
			if (auto* pending = m_viewOpens.PendingMenu(); pending && pending->view == a_id) {
				if (pending->requestId) {
					// A direct open supersedes the launcher; its delayed callback cannot reopen this view.
					if (!pending->launcherNotified) {
						m_osfSettings.CompleteLaunch(pending->requestId, false, "The interface was opened directly.");
					}
					pending->requestId = 0;
					pending->deadline = m_nowSeconds + 30.0;
				}
				if (pending->phase == ViewOpenCoordinator::Phase::Ready) OpenPreparedMenu(a_id);
			}
			return true;
		}
		if (!a_requestId && m_presentation.IsOpen(a_id)) {
			if (manifest->kind == ViewKind::Menu) FailPendingOpen("Another interface was opened.");
			return true;
		}

		// Keep the view hidden until CommitPresentation.

		if (!InstantiateView(*manifest, a_reason)) return false;

		if (manifest->kind == ViewKind::Hud) {
			m_viewOpens.QueueHud(a_id);
			return true;
		}
		// HUD updates and refused opens leave the surface's input owner intact.
		m_surfaces.FinishInteraction("overlay-opened");
		FailPendingOpen("Another interface was opened.");
		m_viewOpens.QueueMenu(a_id, m_nowSeconds + 30.0, a_requestId);
		REX::INFO("Runtime: menu open requested view='{}' request={}", a_id, a_requestId);
		return true;
	}

	void Runtime::FailPendingOpen(std::string_view a_reason, std::string_view a_view)
	{
		const auto* pending = m_viewOpens.PendingMenu();
		if (!pending || (!a_view.empty() && pending->view != a_view)) return;
		const auto opening = m_viewOpens.TakeMenu();
		REX::INFO("Runtime: menu open failed view='{}' request={} reason='{}'", opening->view, opening->requestId, a_reason);
		if (opening->phase != ViewOpenCoordinator::Phase::Loading) {
			m_renderer->SetViewHidden(opening->view, true);
			m_renderer->ResetPresentation();
			m_renderer->Frames()->EndPreparation(false);
		}
		m_presentation.Invalidate();
		if (opening->requestId && !opening->launcherNotified) {
			m_osfSettings.CompleteLaunch(opening->requestId, false, a_reason);
		}
	}

	void Runtime::RestartPendingOpenForReload(std::string_view a_view)
	{
		auto* pending = m_viewOpens.PendingMenu();
		if (!pending || pending->view != a_view) return;
		if (pending->phase != ViewOpenCoordinator::Phase::Loading) {
			if (m_renderer) {
				m_renderer->SetViewHidden(pending->view, true);
				m_renderer->ResetPresentation();
				m_renderer->Frames()->EndPreparation(false);
			}
			m_presentation.Invalidate();
		}
		pending->phase = ViewOpenCoordinator::Phase::Loading;
		pending->deadline = m_nowSeconds + 30.0;
		REX::INFO("Runtime: preserving pending menu open across dev reload view='{}' request={}",
			pending->view, pending->requestId);
	}

	void Runtime::UpdatePendingOpen()
	{
		if (GameSession::ResetPending()) return;
		auto* pending = m_viewOpens.PendingMenu();
		if (!pending) return;
		const auto readiness = ViewOpenReadiness(pending->view);
		if (readiness == ViewOpenCoordinator::Readiness::Missing || readiness == ViewOpenCoordinator::Readiness::InputUnavailable) {
			FailPendingOpen("The interface cannot open right now.");
			return;
		}
		if (pending->phase == ViewOpenCoordinator::Phase::Rendering && m_compositor) {
			const auto expected = m_pointerInput.CaptureSize();
			if (m_compositor->PreparedFrameReady(expected.width, expected.height)) {
				pending->phase = ViewOpenCoordinator::Phase::Ready;
				REX::INFO("Runtime: menu frame prepared view='{}' request={}", pending->view, pending->requestId);
				if (pending->requestId) {
					if (pending->launcherNotified) return; // Replacement frame is ready; still wait for Settings to close.
					pending->launcherNotified = true;
					// Settings may have closed while loading; only open if it accepts completion.
					if (!m_osfSettings.CompleteLaunch(pending->requestId, true)) {
						FailPendingOpen("The launcher request is no longer waiting.");
					} else {
						pending->deadline = m_nowSeconds + 30.0;
					}
				} else OpenPreparedMenu(pending->view);
				return;
			}
		}
		// Time out even if Settings disappears after accepting completion.
		if (m_nowSeconds >= pending->deadline) {
			FailPendingOpen("The interface did not open within 30 seconds.");
		}
	}

	void Runtime::OpenPreparedMenu(std::string_view a_view, std::uint64_t a_requestId)
	{
		if (GameSession::ResetPending()) return;
		if (a_requestId) {
			auto* pending = m_viewOpens.PendingMenu();
			if (!pending || pending->requestId != a_requestId || pending->view != a_view || !pending->launcherNotified) return;
			if (pending->phase != ViewOpenCoordinator::Phase::Ready) {
				// The matching after-close arrived while a replacement frame was being prepared.
				pending->requestId = 0;
				return;
			}
		}
		const auto opening = m_viewOpens.TakeReadyMenu(a_view, a_requestId);
		if (!opening) return;
		// Run after Settings and CursorMenu have processed their close messages.
		m_renderer->Frames()->EndPreparation(true);
		m_presentation.Open(opening->view);
		m_presentation.Invalidate();
		ApplyViewPresentationPolicy();
		REX::INFO("Runtime: prepared menu opened view='{}' request={} active={}",
			opening->view, opening->requestId, m_presentation.IsOpen(opening->view));
	}

	ViewOpenCoordinator::Readiness Runtime::ViewOpenReadiness(std::string_view a_id) const
	{
		using Readiness = ViewOpenCoordinator::Readiness;
		const auto* manifest = m_views.Find(a_id);
		if (!manifest || !m_presentation.IsInstantiated(a_id)) return Readiness::Missing;
		if (manifest->kind == ViewKind::Menu && m_presentation.Suspended()) return Readiness::Suspended;
		if (manifest->kind == ViewKind::Menu && manifest->capturesInput) {
			if (!m_inputCapture.IntegrationAttempted()) return Readiness::WaitingForInput;
			if (!m_inputCapture.IntegrationAvailable()) return Readiness::InputUnavailable;
		}
		return m_viewLoads.GetState(a_id) == ViewLoadState::Finished ? Readiness::Ready : Readiness::Loading;
	}

	void Runtime::DrivePendingOpen()
	{
		const auto ready = m_viewOpens.TakeReady(
			[this](std::string_view a_id) { return ViewOpenReadiness(a_id); });
		for (const auto& id : ready) {
			if (const auto* pending = m_viewOpens.PendingMenu(); pending && pending->view == id) {
				m_renderer->Frames()->BeginPreparation();
				m_presentation.Invalidate();
			} else {
				m_presentation.Open(id);
			}
		}
	}

	void Runtime::DrainViewRegistrations(const std::vector<std::string>& a_ids)
	{
		if (a_ids.empty()) {
			return;
		}
		for (const auto& id : a_ids) {
			// Re-registering would discard page state.
			if (m_presentation.IsInstantiated(id)) {
				REX::DEBUG("Runtime: plugin RegisterView('{}') — already instantiated, left untouched", id);
				continue;
			}
			const auto* m = m_views.Find(id);
			if (!m) {
				REX::WARN("Runtime: plugin RegisterView('{}') ignored — no views/{}/manifest.json was discovered at boot (ids are qualified '<modId>/<view>'; is the view folder installed?)", id, id);
				continue;
			}
			if (HudAutoStartEligible(*m)) {
				PrepareViewOpen(id, "via plugin RegisterView openOnStart");
			} else {
				REX::DEBUG("Runtime: plugin RegisterView('{}') accepted; creation deferred until first open", id);
			}
		}
	}

	void Runtime::ApplyViewPresentationPolicy()
	{
		if (!m_renderer) {
			return;
		}

		if (m_presentation.DesiredCapture() && !m_inputCapture.IntegrationAvailable()) {
			REX::WARN("Runtime: closing a requested menu because required input integration is unavailable");
			FailPendingOpen("Input capture is unavailable.");
			m_presentation.CloseActiveMenu();
		}

		// Block OSF hotkeys before publishing browser visibility or input capture.
		ReconcileInputSuppression();
		m_inputCapture.PublishCapture(m_presentation.DesiredCapture() || static_cast<bool>(m_surfaces.InputRenderer()));
#if defined(OSFUI_GAME_SKYRIM)
		{
			const auto* activeView = m_presentation.ActiveView();
			const bool isPrisma = activeView && activeView->prisma;
			m_activeMenuIsPrisma.store(isPrisma, std::memory_order_release);
			m_activePrismaScrollPx.store(
				isPrisma ? Skyrim::PrismaCompatService::Get().ActiveScrollPixelSize(activeView->id) : 100,
				std::memory_order_relaxed);
			Skyrim::PrismaCompatService::Get().SyncActiveFocus(
				isPrisma ? std::optional<std::string_view>(activeView->id) : std::nullopt);
		}
#endif
		if (!m_presentation.TakeChanged()) {
			ReconcileFrameState();
			return;
		}

		const auto* pending = m_viewOpens.PendingMenu();
		const bool prepare = pending && pending->phase != ViewOpenCoordinator::Phase::Loading;
		auto layers = m_presentation.DesiredLayers();
		if (prepare) {
			for (auto& layer : layers) {
				const auto* manifest = m_views.Find(layer.id);
				if (manifest && manifest->kind == ViewKind::Menu) layer.hidden = layer.id != pending->view;
			}
		}
		for (const auto& layer : layers) {
			m_renderer->SetViewOrder(layer.id, layer.z);
		}
		const auto active = m_presentation.ActiveMenu();
		// Pending menus render without input; the target changes once an ordinary open commits.
		if (active) {
			m_renderer->SetInputTargetView(*active);
		}
		// Send show requests before hide requests. The browser host hides outgoing views immediately.
		for (const auto& layer : layers) {
			if (!layer.hidden) {
				m_osfSettings.ClearFailure("view." + layer.id);
				m_renderer->SetViewHidden(layer.id, false, prepare && pending->requestId && layer.id == pending->view);
			}
		}
		for (const auto& layer : layers) {
			if (layer.hidden) {
				m_renderer->SetViewHidden(layer.id, true);
			}
		}

		const bool desiredCapture = m_presentation.DesiredCapture();
		m_relativePointer.ReconcileOwner(desiredCapture && active ? *active : std::string_view{});
		m_inputCapture.PublishCapture(desiredCapture || static_cast<bool>(m_surfaces.InputRenderer()));

		const bool visible = m_presentation.DesiredVisible();
		const bool wasVisible = m_visible.exchange(visible);
		if (visible && !wasVisible) {
			m_renderer->SetPointerInputEnabled(false);
		}
		if (!visible) {
			m_renderer->SetPointerInputEnabled(true);
		}
		if (m_compositor) {
			if (visible && !wasVisible) {
				// A HUD can become visible while its menu is still preparing. Keep
				// the reveal pending so the committed frame also restores pointer input.
				m_viewReveal.Arm();
			} else if (!prepare) {
				if (!visible) {
					m_viewReveal.Cancel();  // closed while a reveal was still pending
				}
				if (!m_viewReveal.Pending()) {
					m_compositor->SetVisible(visible);
				}
			}
		}

		if (visible) {
			if (!wasVisible) {
				m_pointerInput.CenterCursor();
			}
			if (active) {
				m_pointerInput.QueueMouseMove();  // flushed by Update's coalesced move injection
			}
		}

		// Apply input capture and pause before notifying plugins.
		ReconcileFrameState();
		const std::string shown = (visible && active) ? *active : std::string();
		if (shown != m_lastShownView) {
			const std::string previous = m_lastShownView;
			m_lastShownView = shown;
			const char* reason = (visible == wasVisible) ? "focus" : "overlay";
			if (!previous.empty()) {
				API::BridgeApi::Get().DispatchViewLifecycle(previous, API::ViewLifecyclePhase::kHidden);
				if (m_bridge) {
					Compat::V1::Papyrus::CloseView(*m_bridge, previous);
					m_bridge->Emit(previous, "ui.visibility", nlohmann::json{ { "visible", false }, { "reason", reason } });
				}
			}
			if (!shown.empty()) {
				API::BridgeApi::Get().DispatchViewLifecycle(shown, API::ViewLifecyclePhase::kShown);
				if (m_bridge) {
					m_bridge->Emit(shown, "ui.visibility", nlohmann::json{ { "visible", true }, { "reason", reason } });
				}
			}
		}
		if (visible != wasVisible) {
			REX::INFO("Runtime: overlay visibility -> {} (capture={})", visible, m_inputCapture.CaptureRequested());
		}

		BroadcastViewsData();
	}

	bool Runtime::IsVisible() const
	{
		return m_visible.load();
	}

	void Runtime::DriveBrowserHostRecovery()
	{
		if (m_renderer && m_renderer->RestartPending()) {
			m_browserHostRecovery.DeferResponseWait(m_nowSeconds);
			return;
		}
		m_browserHostRecovery.ObserveHealth(m_nowSeconds);
		if (m_browserHostRecovery.ExpireResponseWait(m_nowSeconds)) {
			REX::ERROR("Runtime: replacement browser host produced no load response in {:.0f}s", BrowserHostRecovery::kResponseTimeoutSeconds);
			if (m_browserHostRecovery.PhaseValue() ==
				BrowserHostRecovery::Phase::Exhausted) {
				REX::ERROR("Runtime: automatic browser-host recovery exhausted; the next explicit menu open will start a fresh retry cycle");
				m_osfSettings.ReportFailure("runtime.renderer", "webview.renderer-failed", "The OSF UI browser did not recover",
					{ { "detail", "The replacement browser did not finish loading." }, { "exhausted", true } });
			}
		}

		if (!m_browserHostRecovery.BeginDueAttempt(m_nowSeconds)) {
			return;
		}
		if (!GameGraphicsHealthy()) {
			OnRendererFailure({ .stage = "game-device", .description = "Starfield's graphics device is unavailable; restarting the browser cannot repair it." });
			return;
		}

		const auto attempt = m_browserHostRecovery.Attempts();
		REX::INFO("Runtime: restarting browser host (attempt {}/{})", attempt, BrowserHostRecovery::kMaxAttempts);
		m_renderer->RestartAfterFailure();

		RehydrateRendererAfterRestart();
	}

	void Runtime::RehydrateRendererAfterRestart()
	{
		if (!m_renderer || !m_bridge) {
			return;
		}

		m_relativePointer.Cancel();
		m_viewRecovery.ClearAll();
		// NavigateView resets each reloaded page; healthy surface hosts retain their grants.
		m_pointerInput.DiscardMouseMove();
		m_viewReveal.Cancel();
		m_inputCapture.ResetBrowserFocus();
		std::size_t reloaded = 0;
		for (const auto& manifest : m_views.All()) {
			if (!m_presentation.IsInstantiated(manifest.id)) {
				continue;
			}
			if (manifest.kind == ViewKind::Hud && m_presentation.IsOpen(manifest.id)) {
				m_presentation.Close(manifest.id);
				m_viewOpens.QueueHud(manifest.id);
			}
			NavigateView(manifest);
			++reloaded;
		}
#if defined(OSFUI_GAME_SKYRIM)
		for (const auto& manifest : Skyrim::PrismaCompatService::Get().RehydrateAll()) {
			if (!m_presentation.IsInstantiated(manifest.id)) continue;
			m_presentation.Close(manifest.id);
			NavigateView(manifest);
			++reloaded;
		}
#endif

		m_presentation.Invalidate(); // the replacement host needs the complete policy
		REX::INFO("Runtime: replayed {} instantiated view(s) to the replacement browser host; menus stay closed and requested HUDs await load", reloaded);
	}

	void Runtime::OnRendererFailure(const BrowserHostClient::FailureEvent& a_event)
	{
		FailPendingOpen("The interface renderer failed.");
		const bool retryable = m_renderer && osfui::browser::IsRetryableFailure(a_event.stage, a_event.errorCode);
		if (!m_browserHostRecovery.OnFailure(m_nowSeconds, retryable)) {
			return;
		}
		UpdateBridgeAvailability();
		m_osfSettings.ReportFailure("runtime.renderer", "webview.renderer-failed",
			"The OSF UI browser stopped working",
			{ { "view", a_event.viewId }, { "stage", a_event.stage }, { "detail", a_event.description }, { "errorCode", a_event.errorCode },
				{ "retrying", retryable && m_browserHostRecovery.PhaseValue() != BrowserHostRecovery::Phase::Exhausted },
				{ "exhausted", m_browserHostRecovery.PhaseValue() == BrowserHostRecovery::Phase::Exhausted } });
		if (retryable) {
			REX::ERROR("Runtime: browser host failed at '{}' for view '{}' (0x{:08X}): {} - closing the overlay; bounded browser-host recovery applies", a_event.stage, a_event.viewId, a_event.errorCode, a_event.description);
			if (m_browserHostRecovery.PhaseValue() ==
				BrowserHostRecovery::Phase::Exhausted) {
				REX::ERROR("Runtime: automatic browser-host recovery exhausted; the next explicit menu open will start a fresh retry cycle");
			}
		} else {
			REX::ERROR("Runtime: renderer failed at '{}' for view '{}' (0x{:08X}): {} - closing the overlay and disabling it for this session", a_event.stage, a_event.viewId, a_event.errorCode, a_event.description);
		}
		m_viewRecovery.ClearAll();

		m_presentation.CloseActiveMenu();
		m_presentation.SetSuspended(true);
		// Release input immediately on failure; stop opening views and draining state.
		ApplyViewPresentationPolicy();
	}

	void Runtime::OnOutputResized(std::uint32_t a_width, std::uint32_t a_height)
	{
		if (a_width == 0 || a_height == 0 || !m_renderer) {
			return;
		}
		const bool fixedScaleformGeometry = MenuEventSink::ChargenOpen();
		const auto view = ViewSizeForOutput(
			{ .width = a_width, .height = a_height }, fixedScaleformGeometry);

		const ViewSize output{ .width = a_width, .height = a_height };
		const auto previousCapture = m_pointerInput.CaptureSize();
		const auto previousView = m_pointerInput.ViewportSize();
		const bool captureChanged =
			output.width != previousCapture.width ||
			output.height != previousCapture.height;
		const bool viewportChanged =
			view.width != previousView.width || view.height != previousView.height;
		if (!captureChanged && !viewportChanged) {
			return;
		}
		FailPendingOpen("The display size changed. Open the interface again.");

		const bool visible = IsVisible();
		if (visible && m_compositor) {
			m_compositor->SetVisible(false);
			m_renderer->SetPointerInputEnabled(false);
			m_viewReveal.Arm();
		}
		m_relativePointer.Cancel();
		m_pointerInput.PublishGeometry(output, view);
		if (captureChanged) {
			m_renderer->Resize(output.width, output.height);
		}
		if (viewportChanged) {
			m_renderer->SetViewport(view.width, view.height);
		}
		REX::INFO("Runtime: Scaleform geometry mode -> {} (ChargenMenu={}, capture {}x{}, viewport {}x{})",
			fixedScaleformGeometry ? "fixed-16:9" : "full-output",
			MenuEventSink::ChargenOpen(),
			a_width, a_height, view.width, view.height);
	}

	void Runtime::UpdateViewReveal()
	{
		const auto* pending = m_viewOpens.PendingMenu();
		if ((pending && pending->phase != ViewOpenCoordinator::Phase::Loading) || !IsVisible() || !m_renderer || !m_compositor || !m_viewReveal.Pending()) {
			return;
		}

		// The frame belongs to this presentation, including a retained prepared menu frame.
		const auto expected = m_pointerInput.CaptureSize();
		const bool frameReady = m_compositor->RevealFrameReady(expected.width, expected.height);

		const auto decision = m_viewReveal.Observe(frameReady, m_nowSeconds);
		if (decision.reveal) {
			m_compositor->SetVisible(true);  // the cached frame is fresh and output-sized
			m_renderer->SetPointerInputEnabled(true);
			m_pointerInput.QueueMouseMove();
			return;
		}
		if (!decision.timedOut) {
			return;
		}

		const auto active = m_presentation.ActiveMenu().value_or("<none>");
		REX::ERROR("Runtime: overlay reveal for '{}' produced no presentable frame in {:.1f}s - closing it and releasing input/pause state", active, decision.heldSeconds);
		OnRendererFailure({ .stage = "host-connection", .description = "overlay reveal timed out" });
	}

}

// Held back from releases with world views (see kWorldViewsEnabled); absent, World Screens disables itself.
#if defined(OSFUI_WORLD_VIEWS) && OSFUI_WORLD_VIEWS
extern "C" __declspec(dllexport) void* OSFUI_RequestSurfaces(std::uint32_t version, std::uint32_t* actual) noexcept
{
	if (actual) *actual = 0;
	if (!OSFUI::API::Supports(OSFUI::API::Surfaces::kVersion, version)) return nullptr;
	if (actual) *actual = OSFUI::API::Surfaces::kVersion;
	return static_cast<OSFUI::API::Surfaces::IService*>(&OSFUI::Runtime::Get().Surfaces());
}
#endif
