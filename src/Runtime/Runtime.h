#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Core/StringUtil.h"
#include "Surfaces/SurfaceService.h"
#include "API/BridgeApi.h"
#include "API/PapyrusApi.h"
#include "Bridge/MessageBridge.h"
#include "Bridge/RetainedStateStore.h"
#include "Composite/OverlayCompositor.h"
#include "Dependency/OSFSettingsClient.h"
#include "Input/GamepadSession.h"
#include "Input/InputCaptureController.h"
#include "Input/PointerInputState.h"
#include "Input/RelativePointerSession.h"
#include "Input/ViewInputGrants.h"
#include "Input/XInputPoller.h"
#include "Render/BrowserHostRecovery.h"
#include "Render/BrowserHostClient.h"
#include "Views/Dev/DevViewReloadWorker.h"
#include "Views/ViewLoadTracker.h"
#include "Views/ViewManager.h"
#include "Views/ViewOpenCoordinator.h"
#include "Views/ViewPresentationController.h"
#include "Views/ViewRecoveryTracker.h"
#include "Views/ViewRevealGate.h"
#include "Views/ViewRequestQueue.h"

namespace OSFUI
{
	class Runtime
	{
	public:
		static Runtime& Get();

		// SFSE lifecycle and post-menu-advance update entry points.
		bool Initialize();
		void OnPostLoad();
		void OnPostPostDataLoad();
		void Update(std::chrono::steady_clock::time_point a_now = std::chrono::steady_clock::now());

		// Safe to query from the window-message thread.
		bool IsVisible() const;
		bool IsInputCaptured() const;

		// Queued requests; applied on the runtime tick.
		void EnqueuePresentationRequest(ViewPresentationRequest a_req);
		void EnqueueOpenView(std::string a_viewId);
		void EnqueueCloseView(std::string a_viewId);
		// Transport threads enqueue; the runtime tick applies.
		void EnqueueRelativePointerCapture(std::string a_viewId, bool a_active);

		// World surfaces (OSFUI_RequestSurfaces); see SurfaceService for thread rules.
		SurfaceService& Surfaces() { return m_surfaces; }

		// Window-message thread.
		bool OnGameWindowKeyboard(const osfui::browser::msg::Keyboard& a_key);
		void OnGameWindowText(const osfui::browser::msg::TextInput& a_text);
		// Activation messages and the runtime's foreground reconciliation both publish here.
		void OnGameWindowActivation(bool a_active);
		void OnGameWindowRecreated();
		void OnGameWindowMouseAbsolute(int a_clientX, int a_clientY, int a_clientW, int a_clientH);
		bool OnGameWindowMouseRelative(int a_dx, int a_dy);
		void OnGameWindowMouseButton(int a_button, bool a_down);
		void OnGameWindowMouseWheel(int a_wheelDelta);

	private:
		Runtime() = default;

		std::shared_ptr<BrowserHostClient> InputRenderer() const;
		void UpdateSurfaceInteraction();
		void DrainSurfacePointer();
		bool m_dataLoaded{false};
		void LoadStartupContent();
		void InitializeEngineIntegration();
		bool InitializeWebRuntime();
		bool InitializeRenderer();
		void WireRendererLifecycleCallbacks();
		void InitializeCompositor();
		void InitializeBridge();
		void InitializeStartupViews();

		// Frame stages (RuntimeFrame.cpp).
		void ProcessLifecycleWork();
		void ProcessBackendState(API::Papyrus::PendingBatch& a_papyrus, std::vector<API::BridgeApi::ViewStateOp>& a_bridgeState);
		void ApplyNativeState(std::vector<API::BridgeApi::ViewStateOp>& a_state);
		void ProcessBackendMessages(const API::Papyrus::PendingBatch& a_papyrus);
		void ReconcileFrameState();
		void CommitPresentation();
		void ProcessRendererNotifications();
		void UpdateBridgeAvailability();
		void ProcessRendererFrame();

		void ApplyPresentationRequests(const std::vector<ViewRequestQueue::Operation>& a_requests);
		// A nonzero request ID prepares only; an ordinary open consumes the retained frame.
		bool PrepareViewOpen(std::string_view a_id, std::string_view a_reason = "on demand", std::uint64_t a_requestId = 0);
		void DrivePendingOpen();
		void FailPendingOpen(std::string_view a_reason, std::string_view a_view = {});
		void RestartPendingOpenForReload(std::string_view a_view);
		void UpdatePendingOpen();
		void OpenPreparedMenu(std::string_view a_view, std::uint64_t a_requestId = 0);
		ViewOpenCoordinator::Readiness ViewOpenReadiness(std::string_view a_id) const;
		void DrainViewRegistrations(const std::vector<std::string>& a_ids);
		void ApplyViewPresentationPolicy();
		void OnOutputResized(std::uint32_t a_width, std::uint32_t a_height);
		void UpdateViewReveal();

		// View loading and per-view recovery (Views/RuntimeViews.cpp).
		bool InstantiateView(const ViewManifest& a_manifest, std::string_view a_reason);
		void NavigateView(const ViewManifest& a_manifest, bool a_preservePendingOpen = false);
		void OnViewLoad(std::string_view a_viewId, bool a_failed, std::string_view a_url,
			std::string_view a_description, int a_errorCode);
		bool HudAutoStartEligible(const ViewManifest& a_manifest) const;
		void TearDownFailedView(const std::string& a_id);
		void DriveRecovery();

		// Browser-host recovery; distinct from a single view failing to load.
		void OnRendererFailure(const BrowserHostClient::FailureEvent& a_event);
		// Deferred until the failure callback has returned; recreates every instantiated view.
		void DriveBrowserHostRecovery();
		void RehydrateRendererAfterRestart();

		// Input policy and routing (Input/RuntimeInput.cpp).
		void ReconcileInputSuppression();
		// Delivers XInput to the active document as `ui.gamepad` events.
		void RouteGamepadInput();

		// Relative-pointer session; callbacks run on the runtime tick.
		void ApplyRelativePointerRequest(const ViewRequestQueue::RelativePointerRequest& a_request);

		// Bridge endpoints, retained state and protocol lifecycle (Bridge/RuntimeBridge.cpp).
		void RegisterPlatformEndpoints(MessageBridge& a_bridge);
		void BroadcastViewsData();
		using ViewSet = std::unordered_set<std::string>;
		const ViewSet* InstantiatedViewsOfMod(std::string_view a_mod) const;
		void PublishModState(std::string_view a_mod, std::string_view a_key, nlohmann::json&& a_value, bool a_sessionScoped);
		void PublishViewsState(std::string_view a_viewId = {});
		void OnViewGreeted(std::string_view a_viewId);
		void OnProtocolFault(std::string_view a_viewId, std::string_view a_code, std::string_view a_message, const nlohmann::json& a_detail, bool a_viewFault);

		void DriveDevTools();
		void PumpPrismaCompat();
		void RefreshInstantiatedViews();
		void PumpDevViewReload();
		nlohmann::json BuildViewsData() const;

		// Fields below are updated by non-overlapping runtime ticks, which may run on different threads.
		// m_developerMode and m_renderer are stable after startup; renderer callbacks run on the tick.

		ViewManager m_views;
		std::unordered_map<std::string, ViewSet, StringUtil::FoldedHash, StringUtil::FoldedEqual> m_viewsByMod;
		std::vector<std::string> m_legacyViews;
		std::shared_ptr<BrowserHostClient> m_renderer;
		SurfaceService m_surfaces;
		std::unique_ptr<OverlayCompositor> m_compositor;
		std::unique_ptr<MessageBridge> m_bridge;
		OSFSettingsClient m_osfSettings;
		std::unique_ptr<DevViewReloadWorker> m_devViewReload;

		bool m_developerMode{ false };       // startup-latched; changes apply next launch
		// Monotonic seconds, sampled once at the start of each update.
		double m_nowSeconds{ 0.0 };
		double m_nextIdleFocusMenuCheck{ 0.0 };
		// SFSE lifecycle producer -> runtime consumer.
		std::atomic_bool m_engineIntegrationPending{ false };

		ViewPresentationController m_presentation;
		ViewOpenCoordinator m_viewOpens;
		ViewLoadTracker m_viewLoads;
		ViewRevealGate m_viewReveal;
		ViewRecoveryTracker m_viewRecovery;
		std::string m_lastShownView;
		std::atomic_bool m_visible{ false };  // runtime -> WndProc/frame-event producer
		std::atomic_bool m_activeMenuIsPrisma{ false };
		std::atomic_int  m_activePrismaScrollPx{ 100 };

		BrowserHostRecovery m_browserHostRecovery;

		// Each input component synchronizes its shared state.
		InputCaptureController m_inputCapture;
		PointerInputState m_pointerInput;
		PointerInputState m_surfacePointer; // fullscreen surface, in surface pixels
		std::weak_ptr<BrowserHostClient> m_lastSurfaceInput;
		bool m_lastSurfaceInputActive{ false };
		RelativePointerSession m_relativePointer;
		ViewInputGrants m_viewInputGrants;
		XInputPoller m_gamepadSource;
		GamepadSession m_gamepadSession;

		RetainedStateStore m_retainedState;
		std::unordered_map<std::string, std::uint32_t> m_viewProtocolFaultCounts;
		std::string m_lastViewsData;

		// Developer tools request (WndProc -> runtime).
		std::atomic_bool m_devToolsRequested{ false };
		std::atomic_bool m_performanceRequested{ false };
	};
}
