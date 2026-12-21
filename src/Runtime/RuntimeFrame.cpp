#include "Compat/V1/PapyrusAdapter.h"
#include "Runtime/Runtime.h"

#include "API/PapyrusApi.h"
#include "Compat/V1/LegacyBridge.h"
#include "Core/GameSession.h"
#include "Input/FocusMenu.h"
#include "Input/FreeCursor.h"
#include "Input/SimPause.h"
#include "Input/MenuEventSink.h"
#include "Input/OverlayInputHook.h"
#if defined(OSFUI_GAME_SKYRIM)
#	include "BrowserMessages.h"
#	include "Skyrim/API/PapyrusSession.h"
#	include "Skyrim/Prisma/PrismaCompatService.h"
#endif

namespace OSFUI
{
	void Runtime::ProcessLifecycleWork()
	{
		if (m_engineIntegrationPending.exchange(false, std::memory_order_acq_rel)) {
			InitializeEngineIntegration();
		}
		// Check once per update whether menus can open.
		const bool suspend = !m_inputCapture.MenuEventsAvailable() || MenuEventSink::TransitionOpen() || !m_browserHostRecovery.IsAvailable();
		if (m_presentation.SetSuspended(suspend) && suspend) {
			FailPendingOpen("The game is changing menus.");
		}
	}

	void Runtime::ProcessBackendState(API::Papyrus::PendingBatch& a_papyrus, std::vector<API::BridgeApi::ViewStateOp>& a_bridgeState)
	{
		// Save state even before a view exists; replay it when the page connects.
		for (auto& state : a_papyrus.states) {
			if (GameSession::ResetPending()) break;
			PublishModState(state.mod, state.key, std::move(state.value), true);
		}
		ApplyNativeState(a_bridgeState);
	}

	void Runtime::ApplyNativeState(std::vector<API::BridgeApi::ViewStateOp>& a_state)
	{
		for (auto& op : a_state) {
			PublishModState(op.mod, op.key, std::move(op.value), false);
		}
	}

	void Runtime::ProcessBackendMessages(const API::Papyrus::PendingBatch& a_papyrus)
	{
		if (m_bridge) {
			for (const auto& event : a_papyrus.events) {
				if (GameSession::ResetPending()) break;
				const auto targets = InstantiatedViewsOfMod(event.mod);
				if (targets) {
					m_bridge->Emit(*targets, std::format("{}.{}", event.mod, event.name),
						nlohmann::json{ { "args", event.args } }, true);
				}
			}
			for (const auto& reply : a_papyrus.replies) {
				if (GameSession::ResetPending()) break;
				if (reply.rejected) {
					m_bridge->RejectTo(reply.token, reply.code, reply.message);
				} else {
					m_bridge->RespondTo(reply.token, reply.value);
				}
			}
		}
		API::BridgeApi::Get().PumpRuntimeCallbacks();
	}

	void Runtime::ReconcileFrameState()
	{
		const auto surface = m_surfaces.InputRenderer();
		const auto* menu = m_presentation.ActiveView();
		const bool menuCapture = menu && menu->capturesInput;
		const bool fullscreen = m_surfaces.FullscreenActive();
		const bool capture = menuCapture || surface;
#if defined(OSFUI_GAME_SKYRIM)
		const bool holdEscape = !capture && OverlayInputHook::ShouldHoldEscapeBlock();
#else
		constexpr bool holdEscape = false;
#endif
		const bool wantsFocusMenu = (menuCapture && menu->useFocusMenu) || static_cast<bool>(surface) || fullscreen ||
			(holdEscape && m_inputCapture.FocusMenuRequested());
		// While closed and not requesting FocusMenu, only poll menuArray on a 250 ms watchdog cadence.
		bool focusMenuInEngine = false;
		if (wantsFocusMenu || m_inputCapture.FocusMenuRequested()) {
			focusMenuInEngine = FocusMenu::IsOpenInEngine();
			m_nextIdleFocusMenuCheck = 0.0;
			m_inputCapture.ReconcileFocusMenu(wantsFocusMenu, focusMenuInEngine, m_nowSeconds);
		} else if (m_nowSeconds >= m_nextIdleFocusMenuCheck) {
			focusMenuInEngine = FocusMenu::IsOpenInEngine();
			m_nextIdleFocusMenuCheck = m_nowSeconds + 0.25;
			m_inputCapture.ReconcileFocusMenu(false, focusMenuInEngine, m_nowSeconds);
		}
		const bool focusReady = wantsFocusMenu ? focusMenuInEngine : true;
		m_inputCapture.ReconcileBrowserFocus(surface ? surface.get() : m_renderer.get(), m_visible.load() || surface, menu || surface, focusReady);
		m_inputCapture.ReconcileControlLayer(capture || holdEscape, IsInputCaptured());
		// A fullscreen surface behaves like a pausing menu.
		SimPause::Apply((menu && menu->pausesGame) || fullscreen);
		FreeCursor::Apply(menuCapture || fullscreen);
		if (m_compositor) m_compositor->SetFullscreenSource(m_surfaces.FullscreenFrames());
	}

	void Runtime::PumpPrismaCompat()
	{
#if defined(OSFUI_GAME_SKYRIM)
		if (!m_renderer || !m_dataLoaded) return;
		struct Host final : Skyrim::PrismaCompatService::RuntimeHost
		{
			Runtime& runtime;
			bool developerMode{ false };
			explicit Host(Runtime& a_rt, bool a_dev) : runtime(a_rt), developerMode(a_dev) {}

			void InstantiatePrismaView(const ViewManifest& a_manifest) override
			{
				if (!runtime.m_renderer || runtime.m_presentation.IsInstantiated(a_manifest.id)) return;
				runtime.NavigateView(a_manifest);
				runtime.m_presentation.AddInstantiated({
					.id = a_manifest.id,
					.kind = ViewKind::Hud,
					.capturesInput = false,
					.pausesGame = false,
					.order = a_manifest.order,
					.useFocusMenu = true,
					.prisma = true,
				});
			}
			void SetViewHidden(std::string_view a_viewId, bool a_hidden) override
			{
				if (a_hidden) {
					runtime.m_presentation.Close(a_viewId);
				} else {
					runtime.m_presentation.Open(a_viewId);
				}
			}
			bool FocusPrismaView(std::string_view a_viewId, bool a_pauseGame, bool a_disableFocusMenu) override
			{
				return runtime.m_presentation.FocusPrismaView(a_viewId, a_pauseGame, a_disableFocusMenu);
			}
			void UnfocusPrismaView(std::string_view a_viewId) override
			{
				runtime.m_presentation.UnfocusPrismaView(a_viewId);
			}
			void SetViewOrder(std::string_view a_viewId, int a_order) override
			{
				runtime.m_presentation.SetOrder(a_viewId, a_order);
			}
			void DestroyPrismaView(std::string_view a_viewId) override
			{
				if (runtime.m_renderer) {
					runtime.m_renderer->SetConsoleHandler(a_viewId, nullptr);
					runtime.m_renderer->DestroyView(a_viewId);
				}
				runtime.m_viewRecovery.Clear(std::string(a_viewId));
				runtime.m_presentation.RemoveInstantiated(a_viewId);
				API::BridgeApi::Get().SetViewInstantiated(a_viewId, false);
			}
			void PostToWeb(std::string_view a_viewId, std::string_view a_json) override
			{
				if (runtime.m_renderer) {
					runtime.m_renderer->SendMessageToWeb(a_viewId, a_json);
				}
			}
			void OpenDevTools(std::string_view a_viewId) override
			{
				if (runtime.m_renderer) {
					runtime.m_renderer->OpenDevTools(a_viewId);
				}
			}
			void RegisterConsoleForwarder(std::string_view a_viewId) override
			{
				if (!runtime.m_renderer) return;
				const std::string id(a_viewId);
				runtime.m_renderer->SetConsoleHandler(id, [id, dev = developerMode](int a_level, std::string a_message) {
					Skyrim::PrismaCompatService::Get().HandleConsole(id, a_level, a_message, dev);
				});
			}
			void DeliverVrKey(std::string_view a_viewId, std::uint32_t a_vk, bool a_down) override
			{
				if (runtime.m_renderer) {
					runtime.m_renderer->SetInputTargetView(a_viewId);
					runtime.m_renderer->InjectKeyEvent(a_vk, a_down);
				}
			}
			void DeliverVrChar(std::string_view a_viewId, std::uint32_t a_codePoint) override
			{
				if (runtime.m_renderer && a_codePoint > 0 && a_codePoint <= 0x10FFFFu) {
					std::string utf8;
					if (a_codePoint <= 0x7Fu) {
						utf8.push_back(static_cast<char>(a_codePoint));
					} else if (a_codePoint <= 0x7FFu) {
						utf8.push_back(static_cast<char>(0xC0u | (a_codePoint >> 6)));
						utf8.push_back(static_cast<char>(0x80u | (a_codePoint & 0x3Fu)));
					} else if (a_codePoint <= 0xFFFFu) {
						utf8.push_back(static_cast<char>(0xE0u | (a_codePoint >> 12)));
						utf8.push_back(static_cast<char>(0x80u | ((a_codePoint >> 6) & 0x3Fu)));
						utf8.push_back(static_cast<char>(0x80u | (a_codePoint & 0x3Fu)));
					} else {
						utf8.push_back(static_cast<char>(0xF0u | (a_codePoint >> 18)));
						utf8.push_back(static_cast<char>(0x80u | ((a_codePoint >> 12) & 0x3Fu)));
						utf8.push_back(static_cast<char>(0x80u | ((a_codePoint >> 6) & 0x3Fu)));
						utf8.push_back(static_cast<char>(0x80u | (a_codePoint & 0x3Fu)));
					}
					runtime.m_renderer->SetInputTargetView(a_viewId);
					runtime.m_renderer->InjectText(osfui::browser::msg::TextInput{ .text = std::move(utf8) });
				}
			}
		} host{ *this, m_developerMode };
		Skyrim::PrismaCompatService::Get().Pump(host);
#endif
	}

	void Runtime::CommitPresentation()
	{
		// Legacy ready callbacks may publish state mid-batch; requests they enqueue belong to the next batch.
		auto lateState = API::BridgeApi::Get().TakePendingState();
		ApplyNativeState(lateState);
		DrivePendingOpen();
		ApplyViewPresentationPolicy();
	}

	void Runtime::ProcessRendererNotifications()
	{
		Compat::V1::Pump();
		if (m_bridge) {
			Compat::V1::Papyrus::Pump(*m_bridge, m_legacyViews, !IsInputCaptured() && !MenuEventSink::TransitionOpen());
		}

		// Install pending native endpoints before incoming pages can call them.
		API::BridgeApi::Get().PumpRuntimeCallbacks();
		if (m_renderer) m_renderer->DrainNotifications();
		m_surfaces.Update(m_dataLoaded);
		if (m_surfaces.TakeInstancesChanged()) RefreshInstantiatedViews();
		if (m_surfaces.TakeCatalogChanged()) BroadcastViewsData();
	}

	void Runtime::UpdateBridgeAvailability()
	{
		const bool overlayAvailable = m_browserHostRecovery.IsAvailable() && m_presentation.HasInstantiatedViews();
		API::BridgeApi::Get().SetBridgeAvailability(overlayAvailable || m_surfaces.HasAvailableViews());
	}

	void Runtime::ProcessRendererFrame()
	{
		if (!m_renderer) return;
		DriveDevTools();
		if (const auto clientSize = OverlayInputHook::GameWindowClientSize()) {
			OnOutputResized(clientSize->width, clientSize->height);
		}
		if (const auto move = m_pointerInput.TakeMouseMove()) {
			m_renderer->InjectMouseMove(move->x, move->y);
		}
		if (m_compositor) {
			m_compositor->Update(); // retire reads and adopt rings even while hidden
#if !defined(OSFUI_GAME_SKYRIM)
			if (m_compositor->Failed()) {
				// Fullscreen surfaces also use this pipeline and hold pause independently of menus.
				const bool fullscreen = m_surfaces.FullscreenActive();
				if (fullscreen) m_surfaces.FinishInteraction("fullscreen-unavailable");
				if (m_browserHostRecovery.PhaseValue() != BrowserHostRecovery::Phase::Disabled) {
					OnRendererFailure({ .stage = "game-device", .description = "The D3D12 overlay cannot draw the game's UI target." });
				} else if (fullscreen) {
					ApplyViewPresentationPolicy();
				}
			} else if (m_surfaces.FullscreenActive() && m_compositor->FullscreenFailed()) {
				// Only the fullscreen source failed. The HUD is still usable.
				m_surfaces.FinishInteraction("fullscreen-unavailable");
				ApplyViewPresentationPolicy();
			}
#endif
		}
		m_renderer->Update(); // starts a newly demanded host in this update
		UpdatePendingOpen();
		UpdateViewReveal();
	}

	void Runtime::Update(std::chrono::steady_clock::time_point a_now)
	{
		if (!m_osfSettings.Available()) return;
		// Other window hooks can swallow focus messages. Repair the browser gate before Back or input is routed.
		OnGameWindowActivation(OverlayInputHook::IsGameWindowActive());
		m_nowSeconds = std::chrono::duration<double>(a_now.time_since_epoch()).count();
		ProcessLifecycleWork();
		// Retire the old session before pumping replies or admitting new page requests.
		// A greeting in this drain must also see the cleared session state.
		auto papyrusBatch = API::Papyrus::TakePendingBatch();
		if (papyrusBatch.resetGeneration) {
			m_retainedState.ClearSessionScoped();
			GameSession::Acknowledge(papyrusBatch.resetGeneration);
			// Queue cache invalidation on each browser pipe before any cancellation
			// can run a rejection handler in a surviving page.
			if (m_renderer) m_renderer->SyncSession();
			m_surfaces.SyncSession();
			if (m_bridge) m_bridge->ResetSession();
			// A fast load can complete between two transition samples. Retire
			// old owners before admitting any opens queued for the new session.
			FailPendingOpen("The game session changed.");
			m_relativePointer.ResetSession();
			m_surfaces.FinishInteraction("game-load");
			if (m_presentation.CloseActiveMenu()) ApplyViewPresentationPolicy();
		}
		ProcessRendererNotifications();
		// A load can start during notification drain. Leave new presentation work
		// queued until the matching reset is applied. Papyrus loops recheck before delivery.
		auto bridgeBatch = GameSession::ResetPending() ? API::BridgeApi::PendingBatch{} :
			API::BridgeApi::Get().TakePendingBatch();
		// State before legacy ready callbacks can publish newer values; messages after view registration.
		ProcessBackendState(papyrusBatch, bridgeBatch.state);
		DrainViewRegistrations(bridgeBatch.viewRegistrations);
		ProcessBackendMessages(papyrusBatch);
		ApplyPresentationRequests(bridgeBatch.presentation);
		PumpPrismaCompat();
		// After notifications drain, before deadlines. Recovery only prepares hidden views.
		if (m_renderer) {
			DriveBrowserHostRecovery();
			DriveRecovery();
		}
		// Reload ends document-owned input before capture/focus reconciliation.
		PumpDevViewReload();
		UpdateSurfaceInteraction();
		CommitPresentation();
		RouteGamepadInput();
		DrainSurfacePointer();
		ProcessRendererFrame();
		UpdateBridgeAvailability();
		// Process queued replies before checking timeouts.
		if (m_bridge) {
			m_bridge->Tick(a_now);
#if defined(OSFUI_GAME_SKYRIM)
			API::Papyrus::PruneRequests(*m_bridge);
#endif
		}
		if (!GameSession::ResetPending()) m_relativePointer.Drain();
		if (!m_lastShownView.empty()) {
			API::BridgeApi::Get().DispatchViewLifecycle(
				m_lastShownView, API::ViewLifecyclePhase::kFrame);
		}
	}
}
