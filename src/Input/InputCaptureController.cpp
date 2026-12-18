#include "Input/InputCaptureController.h"

#include "Core/Log.h"
#include "Dependency/OSFSettingsClient.h"
#include "Input/ControlLayer.h"
#include "Input/FocusMenu.h"
#include "Input/MenuEventSink.h"
#include "Input/OverlayInputHook.h"
#include "Render/BrowserHostClient.h"
#if defined(OSFUI_GAME_SKYRIM)
#	include "Skyrim/Input/SkyrimMouseSink.h"
#endif

namespace OSFUI
{
	bool InputCaptureController::Initialize()
	{
		if (IntegrationAttempted()) return IntegrationAvailable();
		m_integrationState = IntegrationState::Failed;
		m_menuEventsAvailable = MenuEventSink::Install();
		const bool focusMenuRegistered = FocusMenu::Register();
		const bool inputInstalled = OverlayInputHook::Install();
#if defined(OSFUI_GAME_SKYRIM)
		(void)SkyrimMouseSink::Install();
		ControlLayer::PrepareKeyboardCooperativeLevel();
#endif
		if (!m_menuEventsAvailable || !focusMenuRegistered || !inputInstalled) {
			REX::ERROR("Runtime: required input integration is unavailable; menus that capture input will be refused this session");
			return false;
		}
		m_integrationState = IntegrationState::Available;
		REX::INFO("Runtime: game UI input integration prepared before view demand");
		return true;
	}

	bool InputCaptureController::ReconcileSuppression(bool a_wantsCapture, OSFSettingsClient& a_settings)
	{
		if (!a_wantsCapture) {
			// Retry failed releases after the close edge, including cancellation and renderer failure.
			a_settings.ReleaseInputSuppression();
			return true;
		}
		if (a_settings.AcquireInputSuppression()) return true;
		a_settings.ReportFailure("input.hotkey-block", "input.hotkey-block",
			"The WebView cannot capture input because OSF hotkeys could not be blocked");
		return false;
	}

	void InputCaptureController::ReconcileFocusMenu(bool a_wantsCapture, bool a_engineOpen, double a_now)
	{
		const bool wantOpen = a_wantsCapture;
		if (wantOpen != m_focusMenuOpen) {
			m_focusMenuOpen = wantOpen;
			m_focusMenuMismatchSince = -1.0;  // fresh request: full grace window
			if (wantOpen) {
				FocusMenu::Open();
			} else {
				FocusMenu::Close();
			}
			return;
		}

		if (!FocusMenu::IsRegistered()) {
			return;
		}
		if (a_engineOpen == wantOpen) {
			m_focusMenuMismatchSince = -1.0;
			return;
		}
		constexpr double kHealSeconds = 1.0;
		if (m_focusMenuMismatchSince < 0.0) {
			m_focusMenuMismatchSince = a_now;
			return;
		}
		if (a_now - m_focusMenuMismatchSince < kHealSeconds) {
			return;
		}
		REX::WARN("FocusMenu: engine state diverged from requested (want {}, engine {}) for {:.1f}s; re-sending {} (watchdog)", wantOpen ? "open" : "closed", wantOpen ? "closed" : "open", a_now - m_focusMenuMismatchSince, wantOpen ? "kShow" : "kHide");
		m_focusMenuMismatchSince = -1.0;  // re-arm the grace window
		if (wantOpen) {
			FocusMenu::Open();
		} else {
			FocusMenu::Close();
		}
	}

	void InputCaptureController::ReconcileBrowserFocus(
		BrowserHostClient* a_renderer, bool a_visible, bool a_hasActiveMenu, bool a_focusMenuInEngine)
	{
		if (!a_renderer) {
			return;
		}
		if (m_browserFocusRenderer != a_renderer) { m_browserFocusRenderer=a_renderer; m_browserFocusGranted=false; }
		const bool wantsCapture = a_visible && CaptureRequested() && a_hasActiveMenu;
		// Grant only once the engine admits FocusMenu. In forwarded mode this doesn't move OS focus.
		const bool want = wantsCapture && a_focusMenuInEngine;
		if (want == m_browserFocusGranted) {
			return;
		}
		m_browserFocusGranted = want;
		a_renderer->SetInputFocus(want);
	}

	void InputCaptureController::PublishCapture(bool a_wantsCapture)
	{
		if (m_captureRequested.exchange(a_wantsCapture) != a_wantsCapture) {
#if defined(OSFUI_GAME_SKYRIM)
			SkyrimMouseSink::route.Reset();
#endif
			OverlayInputHook::RequestStateRefresh();
		}
	}

	bool InputCaptureController::CaptureRequested() const
	{
		return m_captureRequested.load();
	}

	void InputCaptureController::ResetBrowserFocus()
	{
		m_browserFocusGranted = false;
	}

	void InputCaptureController::ReconcileControlLayer(bool a_wantsCapture, bool a_inputCaptured)
	{
		ControlLayer::Apply(a_wantsCapture);
		FocusMenu::SetGamepadCapture(a_inputCaptured);
	}
}
