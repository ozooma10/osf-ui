#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <nlohmann/json.hpp>

#if !defined(OSFUI_GAME_SKYRIM)
#	include "vendor/OSFSettings.h"
#	include "vendor/OSFSettings_Diagnostics.h"
#	include "vendor/OSFSettings_Launcher.h"
#endif

namespace OSFUI
{
	struct ViewManifest;
	class OSFSettingsClient final
	{
	public:
		bool Initialize();
		void RegisterLaunchers(std::span<const ViewManifest> a_views);
		// Completes with an after-close activation when ready; false means Settings rejected it.
		bool CompleteLaunch(std::uint64_t a_requestId, bool a_ready, std::string_view a_reason = {});
		[[nodiscard]] bool Available() const { return m_available; }
		[[nodiscard]] bool DeveloperMode() const { return m_developerMode; }
		// Empty selects the browser default (Settings without language support).
		[[nodiscard]] std::optional<std::string> Language();
		// Known codes get their user-facing text and severity from Describe; a_message titles anything else.
		void ReportFailure(std::string_view a_id, std::string_view a_code, std::string_view a_message, const nlohmann::json& a_context = nlohmann::json::object());
		void ClearFailure(std::string_view a_id);
		[[nodiscard]] bool AcquireInputSuppression();
		bool ReleaseInputSuppression();

#if defined(OSFUI_GAME_SKYRIM)
		[[nodiscard]] std::string_view TransportOverride() const noexcept { return m_transportOverride; }
		[[nodiscard]] bool PreferDxvkVulkanInterop() const noexcept { return m_enableDxvkVulkanInterop; }
		[[nodiscard]] bool PrismaCompatEnabled() const noexcept { return m_prismaCompat; }
#endif

	private:
#if !defined(OSFUI_GAME_SKYRIM)
		struct IssueText
		{
			OSFSettings::API::Diagnostics::Severity severity{ OSFSettings::API::Diagnostics::Severity::Error };
			std::string title;
			std::string impact;
			std::string nextSteps;
		};
		static IssueText Describe(std::string_view a_code, std::string_view a_message, const nlohmann::json& a_context);
		void ReadStartupBool(const char* a_mod, const char* a_key, bool& a_value);
		void Report(std::string_view a_id, const IssueText& a_issue);
		bool Check(OSFSettings::API::Status a_status, std::string a_operation);

		OSFSettings::API::Client m_settings;
		OSFSettings::API::Diagnostics::Client m_diagnostics;
		OSFSettings::API::Launcher::Client m_launcher;
		OSFSettings::API::HotkeyBlock m_hotkeyBlock{};
		std::unordered_set<std::string> m_failedOperations;
#else
		std::string m_transportOverride{ "auto" };
		bool m_enableDxvkVulkanInterop{ true };
		bool m_prismaCompat{ true };
		bool m_inputSuppressed{ false };
#endif
		bool m_available{};
		bool m_developerMode{};
		std::optional<std::string> m_language;
	};
}
