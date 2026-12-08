#include "Dependency/OSFSettingsClient.h"

#include "Core/Json.h"
#include "API/BridgeApi.h"
#include "Views/ViewManifest.h"
#include "vendor/OSFSettings_Launcher.h"

namespace OSFUI
{
	namespace
	{
		using Status = OSFSettings::API::Status;
		using Severity = OSFSettings::API::Diagnostics::Severity;
		constexpr const char* kRepair = "Check the mod installation and the OSF UI log, then restart Starfield.";
	}

	bool OSFSettingsClient::Initialize()
	{
		const bool settingsAvailable = m_settings.Init();
		const bool diagnosticsAvailable = m_diagnostics.Init();
		m_available = settingsAvailable && m_settings.IsReady() && diagnosticsAvailable;
		if (!m_available) {
			REX::ERROR("OSF UI requires ready OSF Settings services (settings ABI 1.0 and diagnostics ABI 1.0); settings={}, ready={}, diagnostics={}", settingsAvailable, m_settings.IsReady(), diagnosticsAvailable);
			ReportFailure("dependency", "dependency.settings-unavailable", "OSF UI cannot start without compatible OSF Settings services");
			return false;
		}
		ReadStartupBool("osfui", "developerMode", m_developerMode);
		ClearFailure("dependency");
		return true;
	}

	void OSFSettingsClient::RegisterLaunchers(std::span<const ViewManifest> a_views)
	{
		namespace Launcher = OSFSettings::API::Launcher;
		if (!m_launcher.Init()) return; // Optional; direct view opens still work with older Settings.
		for (const auto& view : a_views) {
			if (view.kind != ViewKind::Menu || view.launcherMod.empty() || (view.debugOnly && !m_developerMode)) continue;
			const auto result = m_launcher.Register({
				.modId = view.launcherMod.c_str(), .id = view.id.c_str(), .modTitle = view.launcherModTitle.c_str(),
				.title = view.title.c_str(), .description = view.description.c_str(),
				.open = [](const char*, const char* id, std::uint64_t requestId, void* context) noexcept {
					try {
						if (!API::BridgeApi::Get().RequestLauncherOpen(id, requestId) && context) {
							static_cast<OSFSettingsClient*>(context)->CompleteLaunch(requestId, false, "The interface could not be queued.");
						}
					} catch (const std::exception& e) {
						REX::ERROR("OSFSettingsClient: launcher open callback threw: {}", e.what());
					} catch (...) {
						REX::ERROR("OSFSettingsClient: launcher open callback threw an unknown exception");
					}
				}, .context = this
			});
			if (result != Status::Ok) {
				REX::WARN("Launcher registration for '{}' failed: {}", view.id, static_cast<unsigned>(result));
				continue;
			}
		}
	}

	bool OSFSettingsClient::CompleteLaunch(std::uint64_t a_requestId, bool a_ready, std::string_view a_reason)
	{
		namespace Launcher = OSFSettings::API::Launcher;
		if (!m_launcher) return false;
		const std::string reason(a_reason);
		const Launcher::OpenFn afterClose = [](const char*, const char* id, std::uint64_t requestId, void*) noexcept {
			if (!id) return;
			try {
				API::BridgeApi::Get().ViewRequests().EnqueueView(id, true, requestId);
			} catch (const std::exception& e) {
				REX::ERROR("OSFSettingsClient: launcher afterClose callback threw: {}", e.what());
			} catch (...) {
				REX::ERROR("OSFSettingsClient: launcher afterClose callback threw an unknown exception");
			}
		};
		const auto status = m_launcher.Complete(a_requestId, a_ready ? afterClose : nullptr, nullptr, reason.c_str());
		if (status != Status::Ok && status != Status::UnknownLaunchRequest) {
			REX::WARN("Launcher completion request={} failed: {}", a_requestId, static_cast<unsigned>(status));
		}
		return status == Status::Ok;
	}

	std::optional<std::string> OSFSettingsClient::Language()
	{
		if (m_language) return m_language;
		if (!m_available) return std::nullopt;
		std::string language;
		const auto status = m_settings.GetLanguage(language);
		if (status == Status::NotReady) {
			return m_language;  // translations not loaded yet; ask again later
		}
		if (Check(status, "read language")) {
			m_language = std::move(language);
			REX::INFO("OSF Settings reports game language '{}'", *m_language);
		}
		return m_language;
	}

	void OSFSettingsClient::ReadStartupBool(const char* a_mod, const char* a_key, bool& a_value)
	{
		a_value = false;
		const auto status = m_settings.GetBool(a_mod, a_key, &a_value);
		if (status == Status::Ok) return;
		a_value = false;
		REX::WARN("OSF Settings read failed for {}/{}: status {}; using false until restart", a_mod, a_key, static_cast<unsigned>(status));
		IssueText issue{ Severity::Warning, "An OSF UI startup setting could not be read",
			std::format("{} is disabled for this session.", a_key),
			std::format("Reinstall the {}.json settings schema and restart Starfield.", a_mod) };
		const auto id = std::string("settings.") + a_key;
		Report(id, issue);
	}

	bool OSFSettingsClient::Check(Status a_status, std::string a_operation)
	{
		if (a_status == Status::Ok) {
			m_failedOperations.erase(a_operation);
			return true;
		}
		if (m_failedOperations.insert(a_operation).second) {
			REX::WARN("OSF Settings {} failed: status {}; will retry", a_operation, static_cast<unsigned>(a_status));
		}
		return false;
	}

	void OSFSettingsClient::Report(std::string_view a_id, const IssueText& a_issue)
	{
		if (!m_diagnostics) return;
		const auto id = std::string(a_id);
		const OSFSettings::API::Diagnostics::Issue issue{
			.modId = "osfui", .id = id.c_str(), .severity = a_issue.severity,
			.title = a_issue.title.c_str(), .impact = a_issue.impact.c_str(), .nextSteps = a_issue.nextSteps.c_str()
		};
		m_diagnostics.Report(issue);
	}

	OSFSettingsClient::IssueText OSFSettingsClient::Describe(std::string_view a_code, std::string_view a_message, const nlohmann::json& a_context)
	{
		IssueText result{ Severity::Error, std::string(a_message), {}, kRepair };
		const auto view = Json::Get(a_context, "view", "");
		if (!view.empty()) result.impact = std::format("The view '{}' is unavailable.", view);
		const auto degraded = std::format("The view '{}' may be unavailable or degraded.", view);
		if (a_code == "view.load-retrying") {
			result = { Severity::Warning, "A mod WebView is taking longer to load", degraded,
				"OSF UI is retrying automatically. Check the mod installation if the problem persists." };
		} else if (a_code == "view.load-failed") {
			result.title = "A mod WebView could not load";
		} else if (a_code == "view.protocol-misuse") {
			result = { Severity::Warning, "A mod WebView is sending unsupported requests", degraded,
				"Update the owning mod and OSF UI to compatible versions." };
		} else if (a_code == "webview.renderer-failed") {
			const auto stage = Json::Get(a_context, "stage", "");
			const auto error = Json::Get(a_context, "errorCode", 0u);
			const auto detail = Json::Get(a_context, "detail", "");
			if (!detail.empty()) result.title = error ? std::format("{} (0x{:08X})", detail, error) : detail;
			result.impact = "OSF UI WebViews are closed. OSF Settings remains available.";
			if (Json::Get(a_context, "retrying", false)) {
				result.nextSteps = "OSF UI is restarting its browser. Reopen the view after recovery. If retries stop, opening a view starts a new attempt.";
			} else if (Json::Get(a_context, "exhausted", false)) {
				result.nextSteps = "Automatic browser recovery stopped after three attempts. Open a view to retry, or restart Starfield if the failure persists.";
			} else if (stage == "environment" && error == 0x80070002u) { // ERROR_FILE_NOT_FOUND
				result.title = "Microsoft Edge WebView2 Runtime is missing";
				result.nextSteps = "Install the Microsoft Edge WebView2 Evergreen Runtime from Microsoft's website, then restart Starfield.";
			} else if (stage == "composition-controller") {
				result.nextSteps = "Restart Windows, then repair or reinstall the Microsoft Edge WebView2 Runtime. If the error persists, repair the Microsoft Visual C++ x64 Runtime.";
			} else if (stage == "game-device") {
				result.nextSteps = "Restart Starfield. If graphics-device failures recur, check the graphics driver and game stability.";
			}
		}
		return result;
	}

	void OSFSettingsClient::ReportFailure(std::string_view a_id, std::string_view a_code,
		std::string_view a_message, const nlohmann::json& a_context)
	{
		const auto issue = Describe(a_code, a_message, a_context);
		if (issue.severity == Severity::Error) {
			REX::ERROR("OSF UI failure {} [{}]: {} {}", a_id, a_code, a_message, Json::Dump(a_context));
		} else {
			REX::WARN("OSF UI health {} [{}]: {} {}", a_id, a_code, a_message, Json::Dump(a_context));
		}
		Report(a_id, issue);
	}

	void OSFSettingsClient::ClearFailure(std::string_view a_id)
	{
		if (!m_diagnostics) return;
		const auto id = std::string(a_id);
		m_diagnostics.Clear("osfui", id.c_str());
	}

	bool OSFSettingsClient::AcquireInputSuppression()
	{
		if (m_hotkeyBlock) return true;
		if (!m_available) return false;
		OSFSettings::API::HotkeyBlock block{};
		const auto status = m_settings.AcquireHotkeyBlock(&block);
		if (!Check(status, "acquire hotkey block") || !block) return false;
		m_hotkeyBlock = block;
		ClearFailure("input.hotkey-block");
		return true;
	}

	bool OSFSettingsClient::ReleaseInputSuppression()
	{
		if (!m_hotkeyBlock) return true;
		const auto status = m_settings.ReleaseHotkeyBlock(m_hotkeyBlock);
		if (status != Status::UnknownHotkeyBlock && !Check(status, "release hotkey block")) return false;
		m_hotkeyBlock = 0;
		m_failedOperations.erase("release hotkey block");
		return true;
	}
}
