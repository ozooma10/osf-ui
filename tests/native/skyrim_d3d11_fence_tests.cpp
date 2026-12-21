#include "check.h"
#include "Render/SharedFrameConsumer.h"
#include "Skyrim/Composite/D3D11OverlayRenderer.h"
#include "Skyrim/Composite/DxvkVulkanImporter.h"

#include <d3d11_4.h>
#include <wrl/client.h>

namespace OSFUI::Skyrim
{
	// A successfully imported ring whose first counter poll reports a device failure.
	struct DxvkVulkanImporter::Impl {};
	DxvkVulkanImporter::DxvkVulkanImporter() = default;
	DxvkVulkanImporter::~DxvkVulkanImporter() = default;
	bool DxvkVulkanImporter::AdoptRing(ID3D11Device*, const SharedRingDesc&) { return true; }
	bool DxvkVulkanImporter::IsReady() const noexcept { return true; }
	std::uint64_t DxvkVulkanImporter::ProducedSerial() const noexcept { return UINT64_MAX; }
	bool DxvkVulkanImporter::PrepareSlot(std::uint32_t, std::uint64_t) { return false; }
	ID3D11ShaderResourceView* DxvkVulkanImporter::DestinationSrv() const noexcept { return nullptr; }
	void DxvkVulkanImporter::Release() {}
}

int main()
{
	using namespace OSFUI;
	using namespace OSFUI::Skyrim;
	Microsoft::WRL::ComPtr<ID3D11Device> device;
	Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
	CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
		D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)));
	if (!device) return 1;
	for (bool prepare : { false, true }) {
		auto frames = std::make_shared<SharedFrameConsumer>();
		int fallbacks = 0;
		D3D11OverlayRenderer renderer(frames, [&](std::string_view) { ++fallbacks; });
		CHECK(renderer.Initialize(device.Get(), context.Get(), ActiveTransport::DxvkVulkanInterop));
		SharedRingDesc desc{};
		desc.width = desc.height = 16;
		desc.slotCount = 3;
		frames->SetPresentation(1, true);
		if (prepare) frames->BeginPreparation();
		frames->AnnounceRing(desc);
		CHECK(frames->Publish(0, 42, 16, 16, 1) == SharedFrameState::PublishResult::Accepted);
		renderer.Update();
		CHECK(!renderer.IsVisible() && !fallbacks && !frames->TakeSharedMemoryRequest());
		CHECK(!(prepare ? renderer.PreparedFrameReady(16, 16) : renderer.RevealFrameReady(16, 16)));
		renderer.Update();
		CHECK(frames->TakeSharedMemoryRequest() && fallbacks == 1);
	}
	std::printf("skyrim_d3d11_fence_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
