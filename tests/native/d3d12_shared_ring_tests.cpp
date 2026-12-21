#include "Composite/D3D12SharedRing.h"
#include "Composite/D3D12Compositor.h"
#include "Composite/EngineD3D12.h"
#include "Composite/D3D12Operations.h"
#include "REL/Utility.h"
#include "Surfaces/SurfaceFrames.h"
#include "Render/SharedFrameConsumer.h"
#include "Views/ViewRevealGate.h"
#include "check.h"

#include <dxgi1_6.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace OSFUI
{
	static ID3D12Device* warpDevice;
	static ID3D12CommandQueue* testQueue;
	enum class Fault { None, FenceOnce, SignalOnce, SignalAlways, FullscreenHeap, FullscreenTexture };
	static Fault fault;
	static unsigned fenceAttempts, signalAttempts, textureAttempts;

	HRESULT CreateCompletionFence(ID3D12Device* device, ID3D12Fence** fence)
	{
		++fenceAttempts;
		if (fault == Fault::FenceOnce && fenceAttempts == 1) return E_OUTOFMEMORY;
		return device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence));
	}

	HRESULT SignalCompletion(ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value)
	{
		CHECK(queue == testQueue);
		++signalAttempts;
		if (fault == Fault::SignalAlways || (fault == Fault::SignalOnce && signalAttempts == 1)) return E_OUTOFMEMORY;
		return queue->Signal(fence, value);
	}

	HRESULT CreateFullscreenHeap(ID3D12Device* device, const D3D12_DESCRIPTOR_HEAP_DESC& desc, ID3D12DescriptorHeap** heap)
	{
		if (fault == Fault::FullscreenHeap) return E_OUTOFMEMORY;
		return device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap));
	}

	HRESULT CreateFullscreenTexture(ID3D12Device* device, const D3D12_HEAP_PROPERTIES& heap,
		const D3D12_RESOURCE_DESC& desc, ID3D12Resource** texture)
	{
		if (fault == Fault::FullscreenTexture && ++textureAttempts == 2) return E_OUTOFMEMORY;
		return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(texture));
	}

	EngineD3D12 LocateEngineD3D12()
	{
		D3D12_COMMAND_QUEUE_DESC desc{};
		ID3D12CommandQueue* queue{};
		if (FAILED(warpDevice->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)))) return {};
		warpDevice->AddRef();
		testQueue = queue;
		return { warpDevice, queue };
	}

	static void CheckPipelineReadiness(ID3D12Device* device, Fault scenario = Fault::None)
	{
		warpDevice = device;
		fault = scenario;
		fenceAttempts = signalAttempts = textureAttempts = 0;
		auto frames = std::make_shared<SharedFrameConsumer>();
		D3D12Compositor compositor(frames);
		SharedRingDesc ring{};
		ring.width = ring.height = 16;
		ring.slotCount = 3;
		ring.rowPitch = 64;
		ring.slotBytes = 1024;
		ring.sharedMemory = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 3072, nullptr);
		CHECK(ring.sharedMemory);
		frames->SetPresentation(1, true);
		frames->BeginPreparation();
		frames->AnnounceRing(ring);
		CHECK(frames->Publish(0, 1, 16, 16, 1) == SharedFrameState::PublishResult::Accepted);
		compositor.Update();
		const bool prepared = compositor.PreparedFrameReady(16, 16);
		frames->EndPreparation(true);
		const bool revealable = compositor.RevealFrameReady(16, 16);
		compositor.SetVisible(true);

		ComPtr<ID3D12CommandAllocator> allocator;
		ComPtr<ID3D12GraphicsCommandList> list;
		CHECK(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
		CHECK(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))));
		D3D12_HEAP_PROPERTIES heap{};
		heap.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC target{};
		target.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		target.Width = target.Height = 512;
		target.SampleDesc.Count = target.DepthOrArraySize = target.MipLevels = 1;
		target.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		target.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		ComPtr<ID3D12Resource> buffer;
		CHECK(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &target,
			D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&buffer))));
		if (!list || !buffer) return;
		if (scenario == Fault::FullscreenHeap || scenario == Fault::FullscreenTexture) {
			auto consumer = std::make_shared<SharedFrameConsumer>();
			auto surface = std::make_shared<SurfaceFrames>(consumer);
			consumer->SetPresentation(1, true);
			consumer->SetVisible(true);
			const auto waiting = surface->RecordDraw(list.Get(), device);
			CHECK(!waiting && waiting.error() == SurfaceFrames::DrawError::NotReady);
			auto shared = ring;
			shared.sharedMemory = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 3072, nullptr);
			CHECK(shared.sharedMemory);
			consumer->AnnounceRing(shared);
			CHECK(consumer->Publish(0, 1, 16, 16, 1) == SharedFrameState::PublishResult::Accepted);

			// Complete a real in-world copy before the fullscreen-only allocations.
			auto desc = target;
			desc.Width = desc.Height = 16;
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			desc.Flags = D3D12_RESOURCE_FLAG_NONE;
			ComPtr<ID3D12Resource> output;
			constexpr auto shader = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			CHECK(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
				shader, nullptr, IID_PPV_ARGS(&output))));
			CHECK(surface->Copy(output.Get(), 1, testQueue).submitted == 1);
			ComPtr<ID3D12Fence> fence;
			CHECK(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
			if (!fence) return;
			const auto signal = testQueue->Signal(fence.Get(), 1);
			CHECK(SUCCEEDED(signal));
			if (FAILED(signal)) return;
			CHECK(SUCCEEDED(fence->SetEventOnCompletion(1, nullptr)));
			CHECK(surface->Ready() && surface->Idle());

			compositor.SetFullscreenSource(surface);
			CHECK(!RecordOverlayIntoRenderTarget(list.Get(), buffer.Get(), target));
			CHECK(compositor.FullscreenFailed() && !compositor.Failed());
			// A second draw before the runtime detaches must leave the target alone.
			CHECK(!RecordOverlayIntoRenderTarget(list.Get(), buffer.Get(), target));
			if (scenario == Fault::FullscreenTexture) CHECK(textureAttempts == 2);
			CHECK(!consumer->HasReads() && surface->Copy(output.Get(), 1, testQueue).ready);
			compositor.SetFullscreenSource(nullptr);
			CHECK(!compositor.FullscreenFailed());
			// Fall through to prove the same command list can still draw the HUD.
		}
		const bool drawn = RecordOverlayIntoRenderTarget(list.Get(), buffer.Get(), target);
		CHECK(SUCCEEDED(list->Close()));
		if (scenario == Fault::FenceOnce || scenario == Fault::SignalOnce || scenario == Fault::SignalAlways) {
			using Execute = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
			const auto execute = reinterpret_cast<Execute>(REL::observedSubmit);
			CHECK(drawn && execute);
			if (!execute || !drawn) return;
			ComPtr<ID3D12Fence> audit;
			CHECK(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&audit))));
			if (!audit) return;
			ID3D12CommandList* lists[]{ list.Get() };
			execute(testQueue, 1, lists);
			CHECK(frames->HasReads() && !frames->HasRecorded());
			frames->Completed(reinterpret_cast<std::uintptr_t>(testQueue), 0);
			frames->Completed(reinterpret_cast<std::uintptr_t>(device), 1);
			CHECK(frames->HasReads()); // Earlier values and foreign timelines prove nothing.

			SharedRingDesc fresh = ring;
			fresh.sharedMemory = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 3072, nullptr);
			CHECK(fresh.sharedMemory);
			frames->AnnounceRing(fresh);
			compositor.Update(); // Retry with no further command-list submissions.
			// Wait independently, so even the permanent-failure case can safely tear down the test.
			CHECK(SUCCEEDED(testQueue->Signal(audit.Get(), 1)));
			CHECK(SUCCEEDED(audit->SetEventOnCompletion(1, nullptr)));
			for (int tick = 0; tick < 10; ++tick) compositor.Update();
			if (scenario == Fault::SignalAlways) {
				CHECK(signalAttempts == 3 && compositor.Failed() && !OverlayDrawRequested());
				CHECK(frames->HasReads() && frames->HasPendingRing());
				// Only the independent fence above allows this test to release pinned resources.
				frames->Completed(reinterpret_cast<std::uintptr_t>(testQueue), 1);
			} else {
				CHECK(!frames->HasReads() && !frames->HasPendingRing());
				CHECK(!compositor.Failed() && !frames->TakeRingFailure());
				CHECK(scenario == Fault::SignalOnce ? signalAttempts == 2 : fenceAttempts == 2);
			}
			return;
		}
		frames->DiscardRecorded(reinterpret_cast<std::uintptr_t>(list.Get()));
#ifdef OSFUI_TEST_INVALID_SHADERS
		CHECK(compositor.Failed());
		CHECK(!prepared && !revealable && !drawn);
		CHECK(!frames->TakeRingFailure()); // host restarts cannot fix the game pipeline
#else
		CHECK(!compositor.Failed());
		CHECK(prepared && revealable && drawn);
#endif
	}
}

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
	CheckPipelineReadiness(device.Get());
#ifndef OSFUI_TEST_INVALID_SHADERS
	CheckPipelineReadiness(device.Get(), Fault::FenceOnce);
	CheckPipelineReadiness(device.Get(), Fault::SignalOnce);
	CheckPipelineReadiness(device.Get(), Fault::SignalAlways);
	CheckPipelineReadiness(device.Get(), Fault::FullscreenHeap);
	CheckPipelineReadiness(device.Get(), Fault::FullscreenTexture);
#endif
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
