#include "check.h"

#include "Skyrim/API/PapyrusSerialize.h"
#include "Skyrim/Composite/DxvkInterop.h"
#include "Skyrim/Composite/TransportPolicy.h"
#include "Skyrim/Settings/OSKConfig.h"

#include <cmath>
#include <limits>

using namespace OSFUI::Skyrim;

namespace
{
	void TestTransportPolicy()
	{
		// Native D3D11 default
		CHECK(SelectSkyrimTransport({ .dxvkDetected = false }) == ActiveTransport::NativeD3D11);

		// Windows DXVK + Vulkan interop ready -> zero-copy DXVK Vulkan interop
		CHECK(SelectSkyrimTransport({
			.dxvkDetected = true,
			.dxvkVulkanInteropReady = true,
			.runningUnderWine = false,
			.allowDxvkVulkanInterop = true,
		}) == ActiveTransport::DxvkVulkanInterop);

		// Windows DXVK with Vulkan interop disabled in INI -> SharedMemory
		CHECK(SelectSkyrimTransport({
			.dxvkDetected = true,
			.dxvkVulkanInteropReady = true,
			.allowDxvkVulkanInterop = false,
		}) == ActiveTransport::SharedMemory);

		// Windows DXVK without VK_KHR_external_memory_win32 -> SharedMemory
		CHECK(SelectSkyrimTransport({
			.dxvkDetected = true,
			.dxvkVulkanInteropReady = false,
		}) == ActiveTransport::SharedMemory);

		// Wine / Proton -> always SharedMemory
		CHECK(SelectSkyrimTransport({
			.dxvkDetected = true,
			.dxvkVulkanInteropReady = true,
			.runningUnderWine = true,
		}) == ActiveTransport::SharedMemory);

		// Runtime fallback overrides everything
		CHECK(SelectSkyrimTransport({
			.dxvkDetected = false,
			.fallbackForced = true,
			.preference = TransportPreference::NativeD3D11,
		}) == ActiveTransport::SharedMemory);

		// Explicit INI overrides
		CHECK(ParseTransportPreference("auto") == TransportPreference::Auto);
		CHECK(ParseTransportPreference("D3D11") == TransportPreference::NativeD3D11);
		CHECK(ParseTransportPreference("vulkan") == TransportPreference::DxvkVulkanInterop);
		CHECK(ParseTransportPreference("dxvk") == TransportPreference::DxvkVulkanInterop);
		CHECK(ParseTransportPreference("shared-memory") == TransportPreference::SharedMemory);
		CHECK(ParseTransportPreference("shm") == TransportPreference::SharedMemory);
		CHECK(SelectSkyrimTransport({ .preference = TransportPreference::SharedMemory }) == ActiveTransport::SharedMemory);
		CHECK(SelectSkyrimTransport({ .dxvkDetected = true, .preference = TransportPreference::NativeD3D11 }) == ActiveTransport::SharedMemory);
	}

	void TestOSKConfigIni()
	{
		const auto defaults = ParseOSKConfigIni("");
		CHECK(!defaults.developerMode);
		CHECK(defaults.language.empty());
		CHECK(defaults.transport == "auto");
		CHECK(defaults.dxvkVulkanInterop);

		const auto parsed = ParseOSKConfigIni(R"(
			; comment line
			[General]
			DeveloperMode = true ; inline comment
			Language = "de"

			[Rendering]
			Transport = DXVK # hash comment
			DxvkVulkanInterop = 0
		)");
		CHECK(parsed.developerMode);
		CHECK(parsed.language == "de");
		CHECK(parsed.transport == "dxvk");
		CHECK(!parsed.dxvkVulkanInterop);

		// Invalid boolean keeps default; Skyrim-style b/s prefixes accepted
		const auto prefixed = ParseOSKConfigIni(R"(
			[General]
			bDeveloperMode = invalid_bool
			sLanguage = ja
			sTransport = shared-memory
			bDxvkVulkanInterop = yes
		)");
		CHECK(!prefixed.developerMode);
		CHECK(prefixed.language == "ja");
		CHECK(prefixed.transport == "shared-memory");
		CHECK(prefixed.dxvkVulkanInterop);
	}

	void TestVulkanMemoryTypeHelper()
	{
		CHECK(OSFUI::Vk::SelectMemoryTypeIndex(0b1100u, 0b0110u) == 2u);
		CHECK(OSFUI::Vk::SelectMemoryTypeIndex(0b0001u, 0b0001u) == 0u);
		CHECK(OSFUI::Vk::SelectMemoryTypeIndex(0b1010u, 0b0101u) == ~0u);
	}

	void TestPapyrusCodec()
	{
		using OSFUI::API::Papyrus::FormValue;
		using OSFUI::API::Papyrus::Value;

		const std::vector<Value> args{
			std::monostate{},
			true,
			std::int32_t{-42},
			1.5f,
			std::numeric_limits<float>::quiet_NaN(),
			std::string("Whiterun"),
			FormValue{ 0x0001A2B3u },
		};
		const auto encoded = PapyrusCodec::EncodeArgsJson(args);
		const auto decoded = OSFUI::Json::Parse(encoded);
		CHECK(decoded.has_value() && decoded->is_array() && decoded->size() == 7);
		CHECK((*decoded)[0].is_null());
		CHECK((*decoded)[1].get<bool>() == true);
		CHECK((*decoded)[2].get<int>() == -42);
		CHECK(std::abs((*decoded)[3].get<double>() - 1.5) < 1e-5);
		CHECK((*decoded)[4].is_null());
		CHECK((*decoded)[5].get<std::string>() == "Whiterun");
		CHECK((*decoded)[6]["formId"].get<std::uint32_t>() == 0x0001A2B3u);

		CHECK(PapyrusCodec::ParseReplyToken("12345") == 12345ull);
		CHECK(!PapyrusCodec::ParseReplyToken("0").has_value());
		CHECK(!PapyrusCodec::ParseReplyToken("").has_value());
		CHECK(!PapyrusCodec::ParseReplyToken("12x").has_value());
		CHECK(!PapyrusCodec::ParseReplyToken("-5").has_value());

		CHECK(PapyrusCodec::ParseBoundedJson(R"({"ok":true})").has_value());
		CHECK(!PapyrusCodec::ParseBoundedJson("").has_value());
		CHECK(!PapyrusCodec::ParseBoundedJson("{broken").has_value());
		CHECK(!PapyrusCodec::ParseBoundedJson(R"("abcdef")", 4).has_value());
	}
}

int main()
{
	TestTransportPolicy();
	TestOSKConfigIni();
	TestVulkanMemoryTypeHelper();
	TestPapyrusCodec();
	return 0;
}
