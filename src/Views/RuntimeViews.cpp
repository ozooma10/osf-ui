#include "Compat/V1/PapyrusAdapter.h"
#include "Runtime/Runtime.h"

#include <utility>
#include <vector>

#include "API/BridgeApi.h"
#include "Core/Ids.h"
#include "Core/Log.h"
#if defined(OSFUI_GAME_SKYRIM)
#	include "Skyrim/Prisma/PrismaCompatService.h"
#	include "Skyrim/Prisma/PrismaPathUtil.h"
#endif

namespace OSFUI
{
    bool Runtime::InstantiateView(const ViewManifest& a_manifest, std::string_view a_reason)
	{
		const auto& id = a_manifest.id;
		if (m_presentation.IsInstantiated(id)) {
			return true;
		}
		if (!m_renderer) {
			return false;
		}

		if (m_developerMode) {
			m_renderer->SetConsoleHandler(id, [id](int a_level, std::string a_message) {
				if (a_level == 2) {
					REX::ERROR("Runtime: view '{}' console: {}", id, a_message);
				} else if (a_level == 1) {
					REX::WARN("Runtime: view '{}' console: {}", id, a_message);
				} else {
					REX::DEBUG("Runtime: view '{}' console: {}", id, a_message);
				}
			});
		}

		m_viewRecovery.Clear(id);
		NavigateView(a_manifest);
		m_presentation.AddInstantiated({ id, a_manifest.kind, a_manifest.capturesInput, a_manifest.pausesGame, a_manifest.order });
		RefreshInstantiatedViews();

		REX::INFO("Runtime: view '{}' instantiated {} ({}, capturesInput={}, pausesGame={})", id, a_reason, a_manifest.kind == ViewKind::Hud ? "hud" : "menu", a_manifest.capturesInput, a_manifest.pausesGame);
		if (m_bridge) {
			API::BridgeApi::Get().SetBridgeAvailability(true);
		}
		return true;
	}

	void Runtime::OnViewLoad(std::string_view a_viewId, bool a_failed, std::string_view a_url, std::string_view a_description, int a_errorCode)
	{
		const std::string id(a_viewId);
		// A second load result can already be in the local batch when teardown
		// removes the view and its retry budget.
		if (!m_presentation.IsInstantiated(id)) return;
		// Pointer ownership never survives a navigation.
		m_relativePointer.Cancel(id);
		if (!a_failed && m_browserHostRecovery.CanAcceptResponse()) {
			const auto attempts = m_browserHostRecovery.Attempts();
			m_browserHostRecovery.OnResponse(m_nowSeconds);
			API::BridgeApi::Get().SetBridgeAvailability(true);
			m_osfSettings.ClearFailure("runtime.renderer");
			REX::INFO("Runtime: replacement browser host responded on attempt {}; menus remain closed; requested HUDs resume after loading", attempts);
		}
		m_viewLoads.FinishLoad(id, a_failed);
#if defined(OSFUI_GAME_SKYRIM)
		Skyrim::PrismaCompatService::Get().OnViewLoad(id, a_failed);
		if (a_failed && Skyrim::IsPrismaViewId(id)) m_presentation.Close(id);
#endif
		if (a_failed) FailPendingOpen(a_description, id);
		if (!a_failed) {
			if (m_viewRecovery.Clear(id)) {
				REX::INFO("Runtime: view '{}' recovered ({})", a_viewId, a_url);
			} else {
				REX::INFO("Runtime: view '{}' finished loading ({})", a_viewId, a_url);
			}
			m_osfSettings.ClearFailure("view.load-retrying:" + id);
			m_osfSettings.ClearFailure("view.load-failed:" + id);
			BroadcastViewsData();  // loadState loading -> loaded
			return;
		}
		REX::ERROR("Runtime: view '{}' FAILED to load ({}): {} [{}]", a_viewId, a_url, a_description, a_errorCode);

		const auto recovery = m_viewRecovery.ScheduleFailure(id, m_nowSeconds);
		if(recovery.exhausted) {
			REX::ERROR("view '{}' has exhausted its crash-recovery budget; destroying and unregistering the view (fix its files and relaunch)", a_viewId);
			m_osfSettings.ClearFailure("view.load-retrying:" + id);
			m_osfSettings.ReportFailure("view.load-failed:" + id, "view.load-failed", a_description, { { "view", id }, { "errorCode", a_errorCode } });
			TearDownFailedView(id);
			return;
		}

		REX::WARN("view '{}' load failed; crash-recovery will attempt reload in {:.0f} seconds (attempt {} of {})", a_viewId, recovery.retryDelay, recovery.nextAttempt, ViewRecoveryTracker::kMaxAttempts);
		m_osfSettings.ClearFailure("view.load-failed:" + id);
		m_osfSettings.ReportFailure("view.load-retrying:" + id, "view.load-retrying", a_description,
			{ { "view", id }, { "errorCode", a_errorCode }, { "attemptsLeft", recovery.attemptsRemaining } });
		BroadcastViewsData();  // loadState loading -> failed
	}

	void Runtime::NavigateView(const ViewManifest& a_manifest, bool a_preservePendingOpen)
	{
		const auto& id = a_manifest.id;
		if (!a_preservePendingOpen) {
			FailPendingOpen("The interface was reloaded.", id);
		}
		m_relativePointer.Cancel(id);
		m_viewLoads.BeginLoad(id);
		m_viewInputGrants.ResetPage(id);
		if (m_bridge) {
			// Cancel old requests first; the new page may reuse their IDs.
			m_bridge->OnViewCreated(id);
			Compat::V1::Papyrus::CloseView(*m_bridge, id);
		}
		m_renderer->CreateOrNavigateView(a_manifest);
		API::BridgeApi::Get().SetViewInstantiated(id, true);
		// The renderer keeps geometry across navigation and resends it on reconnect.
	}

	void Runtime::DriveRecovery()
	{
		if (!m_browserHostRecovery.IsAvailable() || !m_renderer) {
			return;
		}

		for (const auto& id : m_viewRecovery.TakeDue(m_nowSeconds)) {
			if (!m_presentation.IsInstantiated(id)) {
				m_viewRecovery.Clear(id);
				continue;
			}
			const auto* manifest = m_views.Find(id);
#if defined(OSFUI_GAME_SKYRIM)
			const auto prisma = Skyrim::PrismaCompatService::Get().RetryManifest(id);
			if (prisma) manifest = &*prisma;
#endif
			if(!manifest) {
				continue;
			}

			const auto attempt = m_viewRecovery.BeginAttempt(id);
			REX::INFO("Runtime: crash-recovery reloading view '{}' (attempt {} of {})", id, attempt, ViewRecoveryTracker::kMaxAttempts);
			NavigateView(*manifest);
		}
	}

	void Runtime::TearDownFailedView(const std::string& a_id)
	{
#if defined(OSFUI_GAME_SKYRIM)
		Skyrim::PrismaCompatService::Get().ForgetFailedView(a_id);
#endif
		m_viewRecovery.Clear(a_id);
		FailPendingOpen("The interface was removed.", a_id);
		m_viewOpens.CancelHud(a_id);
		if (m_renderer) {
			m_renderer->DestroyView(a_id);
		}
		if (m_presentation.RemoveInstantiated(a_id)) {
			ApplyViewPresentationPolicy();  // crash teardown may need to release input/pause now
		}
		RefreshInstantiatedViews();
		API::BridgeApi::Get().SetViewInstantiated(a_id, false);
		UpdateBridgeAvailability();
		if (m_bridge) {
			Compat::V1::Papyrus::CloseView(*m_bridge, a_id);
			m_bridge->OnViewDestroyed(a_id);
		}
		m_viewInputGrants.ResetPage(a_id);
		BroadcastViewsData();
	}

	void Runtime::DriveDevTools()
	{
		if (m_performanceRequested.exchange(false)) {
			auto renderer = m_surfaces.InputRenderer();
			auto view = renderer ? m_surfaces.InputView() : m_presentation.ActiveMenu();
			if (!renderer) renderer = m_renderer;
			if (renderer && view) renderer->SendMessageToWeb(*view,
				R"({"kind":"event","name":"osfui.debug.performance","payload":{}})");
		}
		if (!m_devToolsRequested.exchange(false) || !m_renderer) {
			return;
		}
		if (auto surface = m_surfaces.InputRenderer()) {
			if (const auto view = m_surfaces.InputView()) surface->OpenDevTools(*view);
			return;
		}
		const auto active = m_presentation.ActiveMenu();
		if (!active) {
			REX::DEBUG("Runtime: F12 DevTools — no open menu to inspect");
			return;
		}
		REX::INFO("Runtime: opening DevTools for view '{}'", *active);
		m_renderer->OpenDevTools(*active);
	}

	void Runtime::RefreshInstantiatedViews()
	{
		m_viewsByMod.clear();
		m_legacyViews.clear();
		std::vector<std::string> mods;
		for (const auto& manifest : m_views.All()) {
			const bool overlay = m_presentation.IsInstantiated(manifest.id);
			if (overlay || m_surfaces.IsInstantiated(manifest.id)) {
				const auto mod = Ids::ModOf(manifest.id);
				m_viewsByMod[std::string(mod)].insert(manifest.id);
				if (manifest.legacy && overlay) m_legacyViews.push_back(manifest.id);
				if (m_devViewReload) mods.emplace_back(mod);
			}
		}
		if (m_devViewReload) m_devViewReload->SetMods(std::move(mods));
	}

	void Runtime::PumpDevViewReload()
	{
		if (!m_devViewReload) return;

		bool anyReloaded = false;
		for (const auto& mod : m_devViewReload->DrainCompleted()) {
			anyReloaded = m_surfaces.ReloadMod(mod) || anyReloaded;
			for (const auto& manifest : m_views.All()) {
				if (!m_presentation.IsInstantiated(manifest.id) || Ids::ModOf(manifest.id) != mod) continue;
				RestartPendingOpenForReload(manifest.id);
				NavigateView(manifest, true);
				anyReloaded = true;
				REX::INFO("Runtime: dev reloaded loose view '{}'", manifest.id);
			}
		}
		if (anyReloaded) BroadcastViewsData();
	}

	bool Runtime::HudAutoStartEligible(const ViewManifest& a_manifest) const
	{
		return a_manifest.kind == ViewKind::Hud && a_manifest.openOnStart &&
			(!a_manifest.debugOnly || m_developerMode);
	}

	nlohmann::json Runtime::BuildViewsData() const
	{
		nlohmann::json views = nlohmann::json::array();
		const auto     active = m_presentation.ActiveMenu();
		for (const auto& m : m_views.All()) {
			const bool instantiated = m_presentation.IsInstantiated(m.id);
			const auto state = m_viewLoads.GetState(m.id);
			const char* loadState =
				state == ViewLoadState::Failed   ? "failed" :
				state == ViewLoadState::Finished ? "loaded" :
				instantiated                     ? "loading" : "unloaded";
			views.push_back(nlohmann::json{
				{ "id", m.id },
				{ "title", m.title },
				{ "description", m.description },
				{ "mod", m.mod },
				{ "kind", m.kind == ViewKind::Surface ? "world" : (m.kind == ViewKind::Hud ? "hud" : "menu") },
				{ "interactive", m.kind == ViewKind::Menu },
				{ "open", m_presentation.IsOpen(m.id) },
				{ "focused", active.has_value() && *active == m.id },
				{ "loadState", m.kind == ViewKind::Surface ? m_surfaces.LoadState(m.id) : loadState },
				{ "openOnStart", m.openOnStart },
				{ "debugOnly", m.debugOnly },
			});
		}
		return nlohmann::json{ { "views", std::move(views) } };
	}
}
