#include "check.h"
#include "Skyrim/Input/InputPolicy.h"
#include "Skyrim/API/PapyrusSession.h"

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

static void TestExternalCopy()
{
	using namespace OSFUI::Vk;
	constexpr auto acquire = ExternalCopyBarrier(91, 3, true);
	constexpr auto release = ExternalCopyBarrier(91, 3, false);
	CHECK(acquire.srcQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL && acquire.dstQueueFamilyIndex == 3);
	CHECK(release.srcQueueFamilyIndex == 3 && release.dstQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL);
	CHECK(acquire.oldLayout == VK_IMAGE_LAYOUT_GENERAL && release.newLayout == VK_IMAGE_LAYOUT_GENERAL);
	CHECK(acquire.newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && release.oldLayout == acquire.newLayout);
	CHECK(acquire.dstAccessMask == VK_ACCESS_TRANSFER_READ_BIT && release.srcAccessMask == acquire.dstAccessMask);
	CHECK(acquire.image == release.image && release.image == 91);
	CHECK(!CopyResourcesIdle(VK_TIMEOUT) && !CopyResourcesIdle(-1));
	CHECK(CopyResourcesIdle(VK_SUCCESS) && CopyResourcesIdle(VK_ERROR_DEVICE_LOST));
}

static void TestPapyrusSession()
{
	using namespace OSFUI::API::Papyrus;
	CHECK(SuspendsDispatch(SessionEvent::PreLoad));
	CHECK(!SuspendsDispatch(SessionEvent::NewGame));
	CHECK(!SuspendsDispatch(SessionEvent::PostLoad));
	ReplyTokens requests;
	PendingBatch batch;
	CHECK(requests.Reserve(7, batch));
	CHECK(!requests.Reserve(7, batch));
	batch.replies.resize(ReplyTokens::kCapacity);
	CHECK(!requests.Settle({ .token = 7 }, batch));
	CHECK(!requests.Reserve(8, batch));
	batch.replies.clear();
	CHECK(requests.Settle({ .token = 7, .rejected = true, .code = "dispatch-failed" }, batch));
	CHECK(batch.replies.front().rejected);
	CHECK(!requests.Settle({ .token = 7 }, batch));
	CHECK(requests.Reserve(9, batch));
	CHECK(requests.Reserve(10, batch));
	requests.Prune([](auto id) { return id == 10; });
	CHECK(!requests.Contains(9) && requests.Contains(10));
	requests.Clear();
	CHECK(!requests.Settle({ .token = 10 }, batch));
}

int main()
{
	TestPapyrusSession();
	TestExternalCopy();
	ControlOwnership controls;
	CHECK(controls.Capture(0b1010, 0b0111) == 0b0010);
	CHECK(controls.Release() == 0b0010);
	CHECK(controls.Release() == 0);
	MouseRoute route;
	for (auto source : { MouseSource::DirectInput, MouseSource::Raw, MouseSource::Legacy }) {
		route.Reset();
		CHECK(route.Accept(source));
		CHECK(route.Accept(MouseSource::DirectInput) == (source == MouseSource::DirectInput));
		CHECK(route.Accept(MouseSource::Raw) == (source == MouseSource::Raw));
		CHECK(route.Accept(MouseSource::Legacy) == (source == MouseSource::Legacy));
	}
	TestTransportPolicy();
	TestOSKConfigIni();
	TestVulkanMemoryTypeHelper();
	TestPapyrusCodec();
	std::printf("skyrim_transport_config_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
