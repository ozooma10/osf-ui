#include "BrowserTextureRing.h"
#include "Composite/D3D12Compositor.h"
#include "Composite/D3D12Prologue.h"
#include "Core/Json.h"
#include "Surfaces/SurfaceFrames.h"
#include "check.h"
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <stdexcept>
#include <wrl/client.h>

// This executable has no game queue hook. The copy itself uses the production
// command list, shared handles, resource barriers and completion tracking.
OSFUI::ScopedIgnoreCompositorSubmit::ScopedIgnoreCompositorSubmit() noexcept = default;
OSFUI::ScopedIgnoreCompositorSubmit::~ScopedIgnoreCompositorSubmit() noexcept = default;

namespace
{
	using Microsoft::WRL::ComPtr;
	constexpr UINT width = 32, height = 16;
	constexpr auto shader = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

	void Require(HRESULT result, const char* operation)
	{
		if (FAILED(result))
			throw std::runtime_error(std::format("{} failed (0x{:08X})", operation, static_cast<std::uint32_t>(result)));
	}

	void WaitFor(ID3D12Fence* fence, UINT64 value)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		for (;;) {
			const auto completed = fence->GetCompletedValue();
			if (completed == UINT64_MAX)
				throw std::runtime_error("D3D12 device removed");
			if (completed >= value)
				return;
			if (std::chrono::steady_clock::now() >= deadline)
				throw std::runtime_error("D3D12 fence timeout");
			::Sleep(1);
		}
	}

	void Run()
	{
		ComPtr<IDXGIFactory4>      factory;
		ComPtr<IDXGIAdapter>       warp;
		ComPtr<ID3D12Device>       device;
		ComPtr<ID3D12CommandQueue> queue;
		Require(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "create DXGI factory");
		Require(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "find WARP adapter");
		Require(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "create WARP device");
		D3D12_COMMAND_QUEUE_DESC queueDesc{};
		Require(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)), "create DIRECT queue");
		D3D12_HEAP_PROPERTIES heap{};
		heap.Type = D3D12_HEAP_TYPE_DEFAULT;
		heap.CreationNodeMask = heap.VisibleNodeMask = 1;
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = width;
		desc.Height = height;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		ComPtr<ID3D12Resource> source, output, wrongSize;
		Require(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
					nullptr, IID_PPV_ARGS(&source)),
			"create shared source");
		desc.Flags = D3D12_RESOURCE_FLAG_NONE;
		Require(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, shader, nullptr, IID_PPV_ARGS(&output)), "create destination");
		++desc.Width;
		Require(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, shader, nullptr, IID_PPV_ARGS(&wrongSize)), "create wrong-size destination");

		ComPtr<ID3D12Fence> producer, gate, drained;
		Require(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&producer)), "create producer fence");
		Require(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "create queue gate");
		Require(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&drained)), "create completion fence");
		auto                  consumer = std::make_shared<OSFUI::SharedFrameConsumer>();
		OSFUI::SurfaceFrames  surface(consumer);
		OSFUI::SharedRingDesc ring{};
		ring.slotCount = 1;
		ring.width = width;
		ring.height = height;
		Require(device->CreateSharedHandle(producer.Get(), nullptr, GENERIC_ALL, nullptr, &ring.produceFence), "share producer");
		const auto shared = device->CreateSharedHandle(source.Get(), nullptr, GENERIC_ALL, nullptr, &ring.slotHandles[0]);
		if (FAILED(shared))
			OSFUI::SharedFrameConsumer::CloseHandles(ring);
		Require(shared, "share texture");
		consumer->AnnounceRing(ring);
		consumer->SetPresentation(1, true);
		consumer->SetVisible(true);
		CHECK(consumer->Publish(0, 1, width, height, 1) == OSFUI::SharedFrameState::PublishResult::Accepted);
		CHECK(surface.Copy(output.Get(), 1, queue.Get()).submitted == 0);

		ComPtr<ID3D12CommandAllocator>    allocator;
		ComPtr<ID3D12GraphicsCommandList> list;
		Require(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "create allocator");
		Require(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "create list");
		D3D12_DESCRIPTOR_HEAP_DESC   rtvDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1 };
		ComPtr<ID3D12DescriptorHeap> rtvs;
		Require(device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&rtvs)), "create RTV heap");
		const auto rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
		device->CreateRenderTargetView(source.Get(), nullptr, rtv);
		constexpr float red[]{ 1, 0, 0, 1 };
		list->ClearRenderTargetView(rtv, red, 0, nullptr);
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = { source.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON };
		list->ResourceBarrier(1, &barrier);
		Require(list->Close(), "close producer list");
		ID3D12CommandList* lists[]{ list.Get() };
		queue->ExecuteCommandLists(1, lists);
		Require(queue->Signal(producer.Get(), 1), "signal producer");
		WaitFor(producer.Get(), 1);
		Require(queue->Wait(gate.Get(), 1), "stall copy completion");
		const auto pending = surface.Copy(output.Get(), 1, queue.Get());
		CHECK(!pending.failed && !pending.ready && !pending.idle && pending.submitted == 1 && pending.completed == 0);
		CHECK(!surface.Idle());
		Require(gate->Signal(1), "release copy completion");
		Require(queue->Signal(drained.Get(), 1), "order copy fence");
		WaitFor(drained.Get(), 1);
		CHECK(surface.Idle() && surface.Ready());
		CHECK(!surface.Copy(wrongSize.Get(), 2, queue.Get()).ready && !surface.Ready());
		const auto original = surface.Copy(output.Get(), 1, queue.Get());
		CHECK(original.ready && surface.Ready() && original.submitted == 1 && original.completed == 1);

		auto                               textureDesc = output->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
		UINT64                             bytes{};
		device->GetCopyableFootprints(&textureDesc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
		D3D12_RESOURCE_DESC buffer{};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		buffer.Width = bytes;
		buffer.Height = 1;
		buffer.DepthOrArraySize = 1;
		buffer.MipLevels = 1;
		buffer.SampleDesc.Count = 1;
		heap.Type = D3D12_HEAP_TYPE_READBACK;
		ComPtr<ID3D12Resource> readback;
		Require(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
					nullptr, IID_PPV_ARGS(&readback)),
			"create readback");
		Require(allocator->Reset(), "reset allocator");
		Require(list->Reset(allocator.Get(), nullptr), "reset readback list");
		barrier.Transition = { output.Get(), 0, shader, D3D12_RESOURCE_STATE_COPY_SOURCE };
		list->ResourceBarrier(1, &barrier);
		D3D12_TEXTURE_COPY_LOCATION from{ output.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
		D3D12_TEXTURE_COPY_LOCATION to{ readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
		to.PlacedFootprint = footprint;
		list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
		list->ResourceBarrier(1, &barrier);
		Require(list->Close(), "close readback list");
		queue->ExecuteCommandLists(1, lists);
		Require(queue->Signal(drained.Get(), 2), "signal readback");
		WaitFor(drained.Get(), 2);
		void* data{};
		Require(readback->Map(0, nullptr, &data), "map readback");
		for (UINT row = 0; row < height; ++row) {
			const auto* pixels = reinterpret_cast<const std::uint32_t*>(static_cast<const std::byte*>(data) + footprint.Offset + row * footprint.Footprint.RowPitch);
			CHECK(std::all_of(pixels, pixels + width, [](auto pixel) { return pixel == 0xFFFF0000; }));
		}
		const D3D12_RANGE noWrites{};
		readback->Unmap(0, &noWrites);
		consumer->Disconnect();
		CHECK(!surface.Ready() && surface.Idle());
	}

	void ReadbackAndVerify(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12CommandAllocator* allocator,
		ID3D12GraphicsCommandList* list, ID3D12Fence* fence, UINT64& fenceValue,
		ID3D12Resource* texture, D3D12_RESOURCE_STATES restingState, std::uint32_t expectedBgra)
	{
		auto textureDesc = texture->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
		UINT64 bytes{};
		device->GetCopyableFootprints(&textureDesc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
		D3D12_HEAP_PROPERTIES heap{};
		heap.Type = D3D12_HEAP_TYPE_READBACK;
		heap.CreationNodeMask = heap.VisibleNodeMask = 1;
		D3D12_RESOURCE_DESC buffer{};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		buffer.Width = bytes;
		buffer.Height = 1;
		buffer.DepthOrArraySize = 1;
		buffer.MipLevels = 1;
		buffer.SampleDesc.Count = 1;
		ComPtr<ID3D12Resource> readback;
		Require(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
					nullptr, IID_PPV_ARGS(&readback)),
			"create shared-memory readback");
		Require(allocator->Reset(), "reset shared-memory readback allocator");
		Require(list->Reset(allocator, nullptr), "reset shared-memory readback list");
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = { texture, 0, restingState, D3D12_RESOURCE_STATE_COPY_SOURCE };
		list->ResourceBarrier(1, &barrier);
		D3D12_TEXTURE_COPY_LOCATION from{ texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
		D3D12_TEXTURE_COPY_LOCATION to{ readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
		to.PlacedFootprint = footprint;
		list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
		list->ResourceBarrier(1, &barrier);
		Require(list->Close(), "close shared-memory readback list");
		ID3D12CommandList* lists[]{ list };
		queue->ExecuteCommandLists(1, lists);
		Require(queue->Signal(fence, ++fenceValue), "signal shared-memory readback");
		WaitFor(fence, fenceValue);
		void* data{};
		Require(readback->Map(0, nullptr, &data), "map shared-memory readback");
		for (UINT row = 0; row < height; ++row) {
			const auto* pixels = reinterpret_cast<const std::uint32_t*>(
				static_cast<const std::byte*>(data) + footprint.Offset + row * footprint.Footprint.RowPitch);
			CHECK(std::all_of(pixels, pixels + width, [expectedBgra](auto pixel) { return pixel == expectedBgra; }));
		}
		const D3D12_RANGE noWrites{};
		readback->Unmap(0, &noWrites);
	}

	void RunSharedMemory()
	{
		namespace msg = osfui::browser::msg;
		// Producer: real D3D11 WARP device + TextureRing in Wine shared-memory mode.
		ComPtr<ID3D11Device> d3d11Base;
		ComPtr<ID3D11DeviceContext> d3d11CtxBase;
		constexpr D3D_FEATURE_LEVEL levels[]{ D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
		Require(::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
			levels, 2, D3D11_SDK_VERSION, &d3d11Base, nullptr, &d3d11CtxBase), "create D3D11 WARP device");
		ComPtr<ID3D11Device5> d3d11;
		ComPtr<ID3D11DeviceContext4> d3d11Ctx;
		Require(d3d11Base.As(&d3d11), "query ID3D11Device5");
		Require(d3d11CtxBase.As(&d3d11Ctx), "query ID3D11DeviceContext4");

		// Consumer: real D3D12 WARP device + SurfaceFrames.
		ComPtr<IDXGIFactory4> factory;
		ComPtr<IDXGIAdapter> warp;
		ComPtr<ID3D12Device> device;
		ComPtr<ID3D12CommandQueue> queue;
		Require(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "create DXGI factory (shm)");
		Require(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "find WARP adapter (shm)");
		Require(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "create D3D12 WARP device (shm)");
		D3D12_COMMAND_QUEUE_DESC queueDesc{};
		Require(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)), "create DIRECT queue (shm)");
		ComPtr<ID3D12CommandAllocator> allocator;
		ComPtr<ID3D12GraphicsCommandList> list;
		Require(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "create allocator (shm)");
		Require(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "create list (shm)");
		Require(list->Close(), "close initial list (shm)");
		ComPtr<ID3D12Fence> drained;
		Require(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&drained)), "create completion fence (shm)");
		UINT64 drainedValue = 0;

		D3D12_HEAP_PROPERTIES defaultHeap{};
		defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
		defaultHeap.CreationNodeMask = defaultHeap.VisibleNodeMask = 1;
		D3D12_RESOURCE_DESC texDesc{};
		texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		texDesc.Width = width;
		texDesc.Height = height;
		texDesc.DepthOrArraySize = 1;
		texDesc.MipLevels = 1;
		texDesc.SampleDesc.Count = 1;
		texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		ComPtr<ID3D12Resource> output;
		Require(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc, shader, nullptr, IID_PPV_ARGS(&output)),
			"create shared-memory destination");

		auto consumer = std::make_shared<OSFUI::SharedFrameConsumer>();
		OSFUI::SurfaceFrames surface(consumer);
		consumer->SetPresentation(1, true);
		consumer->SetVisible(true);

		osfui::browser::TextureRing producerRing;
		producerRing.Attach(d3d11, d3d11Ctx, ::GetCurrentProcess(), LUID{}, [&](std::string wire, std::unique_ptr<osfui::browser::PipeWriter::HandleBatch> handles) {
			const auto parsed = OSFUI::Json::Parse(wire);
			CHECK(parsed.has_value());
			if (!parsed) return false;
			const auto type = OSFUI::Json::Get(*parsed, "type", "");
			if (type == msg::Textures::kType) {
				const auto announced = msg::FromJson<msg::Textures>(*parsed);
				CHECK(announced.sharedMemory != 0 && announced.slots.empty() && announced.produceFence == 0);
				CHECK(announced.slotCount == osfui::browser::kRingSlots);
				CHECK(announced.rowPitch >= width * 4 && announced.slotBytes >= static_cast<std::uint64_t>(announced.rowPitch) * height);
				OSFUI::SharedRingDesc desc{};
				desc.sharedMemory = reinterpret_cast<void*>(static_cast<std::uintptr_t>(announced.sharedMemory));
				desc.slotCount = announced.slotCount;
				desc.rowPitch = announced.rowPitch;
				desc.slotBytes = announced.slotBytes;
				desc.width = announced.width;
				desc.height = announced.height;
				if (handles) handles->Release();
				consumer->AnnounceRing(desc);
			} else if (type == msg::Frame::kType) {
				const auto frame = msg::FromJson<msg::Frame>(*parsed);
				CHECK(consumer->Publish(frame.slot, frame.serial, frame.width, frame.height, frame.presentationEpoch, frame.complete) ==
					OSFUI::SharedFrameState::PublishResult::Accepted);
			}
			return true;
		}, osfui::browser::TextureRing::Transport::SharedMemory);

		// Frame 1: clear to distinct RGBA (0x33, 0x66, 0x99, 0xFF) -> BGRA 0xFF336699 (B=0x99, G=0x66, R=0x33, A=0xFF).
		CHECK(!producerRing.Ensure(width, height).has_value());
		const auto slot1 = producerRing.Acquire();
		CHECK(slot1.has_value());
		{
			ComPtr<ID3D11RenderTargetView> rtv;
			Require(d3d11->CreateRenderTargetView(producerRing.Texture(*slot1), nullptr, &rtv), "create D3D11 RTV 1");
			constexpr float color1[]{ 51.0f / 255.0f, 102.0f / 255.0f, 153.0f / 255.0f, 1.0f };
			d3d11Ctx->ClearRenderTargetView(rtv.Get(), color1);
			CHECK(!producerRing.Publish(*slot1, 1, true).has_value());
		}

		// CopyTo path (World Screens)
		const auto copy1 = surface.Copy(output.Get(), 1, queue.Get());
		CHECK(!copy1.failed && copy1.submitted == 1);
		Require(queue->Signal(drained.Get(), ++drainedValue), "drain copy1");
		WaitFor(drained.Get(), drainedValue);
		CHECK(surface.Idle() && surface.Ready());
		ReadbackAndVerify(device.Get(), queue.Get(), allocator.Get(), list.Get(), drained.Get(), drainedValue,
			output.Get(), shader, 0xFF336699u);

		// RecordDraw path (Fullscreen surface / local D3D12 SRV upload)
		Require(allocator->Reset(), "reset draw allocator");
		Require(list->Reset(allocator.Get(), nullptr), "reset draw list");
		const auto drawn = surface.RecordDraw(list.Get(), device.Get());
		CHECK(drawn.has_value() && drawn->texture != nullptr && drawn->width == width && drawn->height == height);
		Require(list->Close(), "close draw list");
		ID3D12CommandList* drawLists[]{ list.Get() };
		queue->ExecuteCommandLists(1, drawLists);
		const std::array<std::uintptr_t, 1> drawIds{ reinterpret_cast<std::uintptr_t>(list.Get()) };
		Require(queue->Signal(drained.Get(), ++drainedValue), "drain draw1");
		consumer->Submitted(drawIds, reinterpret_cast<std::uintptr_t>(queue.Get()), drainedValue);
		WaitFor(drained.Get(), drainedValue);
		consumer->Completed(reinterpret_cast<std::uintptr_t>(queue.Get()), drainedValue);
		ReadbackAndVerify(device.Get(), queue.Get(), allocator.Get(), list.Get(), drained.Get(), drainedValue,
			drawn->texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, 0xFF336699u);

		// Frame 2: acknowledge released slots and verify a new frame updates pixels cleanly.
		const auto releases = consumer->TakeReleases();
		for (std::uint32_t s = 0; s < releases.size(); ++s) {
			if (releases[s]) CHECK(producerRing.Acknowledge(s, releases[s]));
		}
		const auto slot2 = producerRing.Acquire();
		CHECK(slot2.has_value());
		{
			ComPtr<ID3D11RenderTargetView> rtv;
			Require(d3d11->CreateRenderTargetView(producerRing.Texture(*slot2), nullptr, &rtv), "create D3D11 RTV 2");
			constexpr float color2[]{ 0.0f, 1.0f, 0.0f, 1.0f };
			d3d11Ctx->ClearRenderTargetView(rtv.Get(), color2);
			CHECK(!producerRing.Publish(*slot2, 1, true).has_value());
		}
		const auto copy2 = surface.Copy(output.Get(), 1, queue.Get());
		CHECK(!copy2.failed && copy2.submitted == 2);
		Require(queue->Signal(drained.Get(), ++drainedValue), "drain copy2");
		WaitFor(drained.Get(), drainedValue);
		CHECK(surface.Idle() && surface.Ready());
		ReadbackAndVerify(device.Get(), queue.Get(), allocator.Get(), list.Get(), drained.Get(), drainedValue,
			output.Get(), shader, 0xFF00FF00u);

		producerRing.Detach();
		consumer->Disconnect();
		CHECK(!surface.Ready() && surface.Idle());
	}
}

int main()
{
	try {
		Run();
		RunSharedMemory();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "%s\n", e.what());
		return 1;
	}
	std::printf("surface_frames_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
