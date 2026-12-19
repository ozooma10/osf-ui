#include "Composite/D3D12SharedRing.h"
#include "Render/SharedFrameConsumer.h"
#include "Views/ViewRevealGate.h"
#include "check.h"

#include <dxgi1_6.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

int main()
{
	using namespace OSFUI;
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGIAdapter1> warp;
	ComPtr<ID3D12Device> device;
	CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
	CHECK(factory && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
	CHECK(warp && SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
	if (!device) return 1;
	ComPtr<ID3D12DescriptorHeap> heap;
	const D3D12_DESCRIPTOR_HEAP_DESC desc{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
		SharedRingDesc::kMaxSlots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
	CHECK(SUCCEEDED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap))));
	if (!heap) return 1;
	const auto stride = device->GetDescriptorHandleIncrementSize(desc.Type);

	SharedFrameConsumer frames;
	D3D12SharedRing ring;
	ViewRevealGate gate;
	frames.SetPresentation(1, true);
	const auto publish = [&](SharedRingDesc replacement) {
		gate.Arm();
		frames.AnnounceRing(replacement);
		CHECK(frames.Publish(0, 42, 16, 16, 1) == SharedFrameState::PublishResult::Accepted);
		CHECK(frames.Latest().has_value());
		// The descriptor may be newer than the compositor's working ring.
		CHECK(!ring.RevealFrameReady(frames, 16, 16));
		ring.AdoptPending(frames, device.Get(), heap.Get(), stride);
	};
	const auto failed = [&] {
		CHECK(!ring.IsReady() && !frames.HasPendingRing() && !frames.Latest());
		CHECK(!gate.Observe(ring.RevealFrameReady(frames, 16, 16), 0).reveal && gate.Pending());
		CHECK(frames.TakeRingFailure());
		CHECK(frames.Publish(1, 43, 16, 16, 1) == SharedFrameState::PublishResult::Discarded);
		CHECK(!frames.TakeRingFailure());
		frames.Disconnect();
	};

	SharedRingDesc replacement{};
	replacement.width = replacement.height = 16;
	replacement.slotCount = 3;
	replacement.rowPitch = 64;
	replacement.slotBytes = 1024;
	// Use a real mapping with insufficient rights for a read view.
	HANDLE mapping = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 3072, nullptr);
	CHECK(mapping && ::DuplicateHandle(::GetCurrentProcess(), mapping, ::GetCurrentProcess(),
		&replacement.sharedMemory, SECTION_QUERY, FALSE, 0));
	if (!replacement.sharedMemory) return 1;
	publish(replacement);
	failed();

	// A fresh, readable ring must recover the reveal.
	replacement.sharedMemory = mapping;
	publish(replacement);
	CHECK(ring.IsReady() && !frames.TakeRingFailure());
	CHECK(!ring.RevealFrameReady(frames, 32, 16));
	CHECK(!frames.RevealReady(ring.activeGeneration, 41, 16, 16));
	CHECK(!frames.RevealReady(ring.activeGeneration, UINT64_MAX, 16, 16));
	CHECK(gate.Observe(ring.RevealFrameReady(frames, 16, 16), 1).reveal);

	// Force OpenSharedHandle to fail on replacement with a fence in a texture slot.
	ComPtr<ID3D12Fence> fence;
	CHECK(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence))));
	if (!fence) return 1;
	replacement.sharedMemory = nullptr;
	CHECK(SUCCEEDED(device->CreateSharedHandle(fence.Get(), nullptr, GENERIC_ALL, nullptr, &replacement.produceFence)));
	for (UINT i = 0; i < replacement.slotCount; ++i) {
		CHECK(SUCCEEDED(device->CreateSharedHandle(fence.Get(), nullptr, GENERIC_ALL, nullptr, &replacement.slotHandles[i])));
	}
	publish(replacement);
	failed();
	ring.Release();
	std::printf("d3d12_shared_ring_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
