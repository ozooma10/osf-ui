#include "Dependency/OSFSettingsClient.h"
#include "Skyrim/Composite/EngineD3D11.h"
#include "Skyrim/Settings/OSKConfig.h"

#include "Core/Json.h"
#include "Core/Log.h"
#include "Core/Utf8Path.h"
#include "Core/Version.h"
#include "Views/ViewManifest.h"

#include <fstream>
#include <sstream>

namespace OSFUI::Skyrim
{
	const std::filesystem::path& ConfigIniPath();
}

namespace OSFUI
{
	bool OSFSettingsClient::Initialize()
	{
		m_available = true;
		m_developerMode = false;
		m_transportOverride = "auto";
		m_enableDxvkVulkanInterop = true;
		m_prismaCompat = true;
		m_language.reset();

		const auto& iniPath = Skyrim::ConfigIniPath();
		std::ifstream in(iniPath, std::ios::binary);
		if (in) {
			std::ostringstream ss;
			ss << in.rdbuf();
			const auto parsed = Skyrim::ParseOSKConfigIni(ss.str());
			m_developerMode = parsed.developerMode;
			m_transportOverride = parsed.transport;
			m_enableDxvkVulkanInterop = parsed.dxvkVulkanInterop;
			m_prismaCompat = parsed.prismaCompat;
			if (!parsed.language.empty()) {
				m_language = parsed.language;
			}
			REX::INFO("{}: loaded settings from {} (devMode={}, transport={}, dxvkVulkanInterop={}, prismaCompat={}, language='{}')",
				kPluginName, Utf8Path(iniPath), m_developerMode, m_transportOverride,
				m_enableDxvkVulkanInterop, m_prismaCompat, m_language.value_or(""));
		} else {
			REX::INFO("{}: no {} found; using defaults (devMode=false, transport=auto, dxvkVulkanInterop=true, prismaCompat=true)",
				kPluginName, Utf8Path(iniPath));
		}

		Skyrim::ConfigureTransportOptions(m_transportOverride, m_enableDxvkVulkanInterop);
		return true;
	}

	void OSFSettingsClient::RegisterLaunchers(std::span<const ViewManifest> a_views)
	{
		std::size_t menuCount = 0;
		for (const auto& view : a_views) {
			if (view.kind == ViewKind::Menu) ++menuCount;
		}
		REX::DEBUG("{}: {} menu view(s) discovered", kPluginName, menuCount);
	}

	bool OSFSettingsClient::CompleteLaunch(std::uint64_t, bool, std::string_view)
	{
		return false;
	}

	std::optional<std::string> OSFSettingsClient::Language()
	{
		if (!m_language) {
			// Empty selects the browser's default locale (OS / system language).
			m_language = std::string{};
		}
		return m_language;
	}

	void OSFSettingsClient::ReportFailure(std::string_view a_id, std::string_view a_code,
		std::string_view a_message, const nlohmann::json& a_context)
	{
		REX::ERROR("{} failure {} [{}]: {} {}", kPluginName, a_id, a_code, a_message, Json::Dump(a_context));
	}

	void OSFSettingsClient::ClearFailure(std::string_view a_id)
	{
		REX::DEBUG("{} cleared failure {}", kPluginName, a_id);
	}

	bool OSFSettingsClient::AcquireInputSuppression()
	{
		m_inputSuppressed = true;
		return true;
	}

	bool OSFSettingsClient::ReleaseInputSuppression()
	{
		m_inputSuppressed = false;
		return true;
	}
}
