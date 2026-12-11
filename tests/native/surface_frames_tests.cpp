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

	void TestSharedMemoryLayoutValidation()
	{
		using OSFUI::SharedRingDesc;
		CHECK(SharedRingDesc::HasValidSharedMemoryLayout(3440, 1440, 4, 13824, 19906560ull));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(0, 16, 4, 256, 4096));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(32, 0, 4, 256, 4096));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(SharedRingDesc::kMaxDimension + 1, 16, 4, (SharedRingDesc::kMaxDimension + 1) * 4u, 1ull << 30));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(32, SharedRingDesc::kMaxDimension + 1, 4, 256, 1ull << 30));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(32, 16, 0, 256, 4096));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(32, 16, static_cast<std::uint32_t>(SharedRingDesc::kMaxSlots + 1), 256, 4096));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(32, 16, 4, 32 * 4 - 1, 4096));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(32, 16, 4, 256, 256 * 16 - 1));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(32, 16, 4, 256, 0));
		CHECK(!SharedRingDesc::HasValidSharedMemoryLayout(32, 16, 2, 256, ((std::numeric_limits<std::uint64_t>::max)() / 2u) + 1u));
	}

	template <class ExpectedPixelFn>
	void ReadbackAndVerify(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12CommandAllocator* allocator,
		ID3D12GraphicsCommandList* list, ID3D12Fence* fence, UINT64& fenceValue,
		ID3D12Resource* texture, D3D12_RESOURCE_STATES restingState, ExpectedPixelFn&& expectedPixel)
	{
		auto textureDesc = texture->GetDesc();
		const auto texWidth = static_cast<UINT>(textureDesc.Width);
		const auto texHeight = textureDesc.Height;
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
		bool allMatch = true;
		for (UINT row = 0; row < texHeight && allMatch; ++row) {
			const auto* pixels = reinterpret_cast<const std::uint32_t*>(
				static_cast<const std::byte*>(data) + footprint.Offset + row * footprint.Footprint.RowPitch);
			for (UINT col = 0; col < texWidth; ++col) {
				if (pixels[col] != expectedPixel(col, row)) {
					allMatch = false;
					break;
				}
			}
		}
		CHECK(allMatch);
		const D3D12_RANGE noWrites{};
		readback->Unmap(0, &noWrites);
	}

	std::uint32_t PatternPixel(UINT x, UINT y, std::uint32_t frameTag)
	{
		return 0xFF000000u | (((y * 13u + frameTag * 37u) & 0xFFu) << 16) |
			(((x * 7u + frameTag * 19u) & 0xFFu) << 8) |
			(((x * 3u + y * 5u + frameTag * 11u) & 0xFFu));
	}

	void UploadPattern(ID3D11DeviceContext* ctx, ID3D11Texture2D* texture, UINT w, UINT h, std::uint32_t frameTag)
	{
		std::vector<std::uint32_t> pixels(static_cast<std::size_t>(w) * h);
		for (UINT y = 0; y < h; ++y) {
			for (UINT x = 0; x < w; ++x) {
				pixels[static_cast<std::size_t>(y) * w + x] = PatternPixel(x, y, frameTag);
			}
		}
		ctx->UpdateSubresource(texture, 0, nullptr, pixels.data(), w * 4u, 0);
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

		const auto createOutput = [&](UINT w, UINT h) {
			D3D12_HEAP_PROPERTIES defaultHeap{};
			defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
			defaultHeap.CreationNodeMask = defaultHeap.VisibleNodeMask = 1;
			D3D12_RESOURCE_DESC texDesc{};
			texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
			texDesc.Width = w;
			texDesc.Height = h;
			texDesc.DepthOrArraySize = 1;
			texDesc.MipLevels = 1;
			texDesc.SampleDesc.Count = 1;
			texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			ComPtr<ID3D12Resource> out;
			Require(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc, shader, nullptr, IID_PPV_ARGS(&out)),
				"create shared-memory destination");
			return out;
		};
		auto output = createOutput(width, height);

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
				CHECK(OSFUI::SharedRingDesc::HasValidSharedMemoryLayout(
					announced.width, announced.height, announced.slotCount, announced.rowPitch, announced.slotBytes));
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

		const auto ackReleases = [&] {
			std::uint32_t count = 0;
			const auto releases = consumer->TakeReleases();
			for (std::uint32_t s = 0; s < releases.size(); ++s) {
				if (releases[s]) {
					CHECK(producerRing.Acknowledge(s, releases[s]));
					++count;
				}
			}
			return count;
		};
		const auto executeDrawAndVerify = [&](UINT expectedW, UINT expectedH, auto&& expectedPixel) {
			Require(allocator->Reset(), "reset draw allocator");
			Require(list->Reset(allocator.Get(), nullptr), "reset draw list");
			const auto drawn = surface.RecordDraw(list.Get(), device.Get());
			CHECK(drawn.has_value() && drawn->texture != nullptr && drawn->width == expectedW && drawn->height == expectedH);
			Require(list->Close(), "close draw list");
			ID3D12CommandList* drawLists[]{ list.Get() };
			queue->ExecuteCommandLists(1, drawLists);
			const std::array<std::uintptr_t, 1> drawIds{ reinterpret_cast<std::uintptr_t>(list.Get()) };
			Require(queue->Signal(drained.Get(), ++drainedValue), "drain draw");
			consumer->Submitted(drawIds, reinterpret_cast<std::uintptr_t>(queue.Get()), drainedValue);
			WaitFor(drained.Get(), drainedValue);
			consumer->Completed(reinterpret_cast<std::uintptr_t>(queue.Get()), drainedValue);
			ReadbackAndVerify(device.Get(), queue.Get(), allocator.Get(), list.Get(), drained.Get(), drainedValue,
				drawn->texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, expectedPixel);
		};

		// Frame 1: clear to distinct RGBA (0x33, 0x66, 0x99, 0xFF) -> BGRA 0xFF336699 (B=0x99, G=0x66, R=0x33, A=0xFF).
		CHECK(!producerRing.Ensure(width, height).has_value());
		const auto slot1 = producerRing.Acquire();
		CHECK(slot1.has_value() && *slot1 == 0);
		{
			ComPtr<ID3D11RenderTargetView> rtv;
			Require(d3d11->CreateRenderTargetView(producerRing.Texture(*slot1), nullptr, &rtv), "create D3D11 RTV 1");
			constexpr float color1[]{ 51.0f / 255.0f, 102.0f / 255.0f, 153.0f / 255.0f, 1.0f };
			d3d11Ctx->ClearRenderTargetView(rtv.Get(), color1);
			CHECK(!producerRing.Publish(*slot1, 1, true).has_value());
		}

		// CopyTo path first (World Screens — verifies CopyTo works without allocating local draw textures).
		const auto copy1 = surface.Copy(output.Get(), 1, queue.Get());
		CHECK(!copy1.failed && copy1.submitted == 1);
		Require(queue->Signal(drained.Get(), ++drainedValue), "drain copy1");
		WaitFor(drained.Get(), drainedValue);
		CHECK(surface.Idle() && surface.Ready());
		ReadbackAndVerify(device.Get(), queue.Get(), allocator.Get(), list.Get(), drained.Get(), drainedValue,
			output.Get(), shader, [](UINT, UINT) { return 0xFF336699u; });

		// RecordDraw path (Fullscreen surface — lazily allocates local D3D12 SRV textures).
		executeDrawAndVerify(width, height, [](UINT, UINT) { return 0xFF336699u; });

		// Wrap past kRingSlots with non-uniform per-(x, y) patterns to verify row-pitch stride,
		// release acknowledgements, and slot-0 reuse on both Copy() and RecordDraw().
		std::uint32_t totalAcked = 0;
		bool reusedSlot0 = false;
		std::uint64_t expectedSubmitted = 1;
		for (std::uint32_t frameTag = 2; frameTag <= osfui::browser::kRingSlots + 2; ++frameTag) {
			totalAcked += ackReleases();
			const auto slot = producerRing.Acquire();
			CHECK(slot.has_value());
			if (*slot == 0) reusedSlot0 = true;
			UploadPattern(d3d11Ctx.Get(), producerRing.Texture(*slot), width, height, frameTag);
			CHECK(!producerRing.Publish(*slot, 1, true).has_value());
			const auto copy = surface.Copy(output.Get(), 1, queue.Get());
			CHECK(!copy.failed && copy.submitted == ++expectedSubmitted);
			Require(queue->Signal(drained.Get(), ++drainedValue), "drain copy loop");
			WaitFor(drained.Get(), drainedValue);
			CHECK(surface.Idle() && surface.Ready());
			const auto pattern = [frameTag](UINT x, UINT y) { return PatternPixel(x, y, frameTag); };
			ReadbackAndVerify(device.Get(), queue.Get(), allocator.Get(), list.Get(), drained.Get(), drainedValue,
				output.Get(), shader, pattern);
			if (*slot == 0) {
				executeDrawAndVerify(width, height, pattern);
			}
		}
		CHECK(totalAcked >= osfui::browser::kRingSlots);
		CHECK(reusedSlot0);

		// Resize to a different non-64-aligned dimension (50x12 -> 200-byte rows inside 256-byte pitch)
		// and verify adoption, Copy(), and RecordDraw() after ring replacement.
		constexpr UINT resizedWidth = 50, resizedHeight = 12;
		auto resizedOutput = createOutput(resizedWidth, resizedHeight);
		CHECK(!producerRing.Ensure(resizedWidth, resizedHeight).has_value());
		const auto resizedSlot = producerRing.Acquire();
		CHECK(resizedSlot.has_value() && *resizedSlot == 0);
		constexpr std::uint32_t resizeTag = 99;
		UploadPattern(d3d11Ctx.Get(), producerRing.Texture(*resizedSlot), resizedWidth, resizedHeight, resizeTag);
		CHECK(!producerRing.Publish(*resizedSlot, 1, true).has_value());
		const auto copyResized = surface.Copy(resizedOutput.Get(), 2, queue.Get());
		CHECK(!copyResized.failed && copyResized.submitted == ++expectedSubmitted);
		Require(queue->Signal(drained.Get(), ++drainedValue), "drain resized copy");
		WaitFor(drained.Get(), drainedValue);
		CHECK(surface.Idle() && surface.Ready());
		const auto resizedPattern = [](UINT x, UINT y) { return PatternPixel(x, y, resizeTag); };
		ReadbackAndVerify(device.Get(), queue.Get(), allocator.Get(), list.Get(), drained.Get(), drainedValue,
			resizedOutput.Get(), shader, resizedPattern);
		executeDrawAndVerify(resizedWidth, resizedHeight, resizedPattern);

		producerRing.Detach();
		consumer->Disconnect();
		CHECK(!surface.Ready() && surface.Idle());
	}
}

int main()
{
	try {
		TestSharedMemoryLayoutValidation();
		Run();
		RunSharedMemory();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "%s\n", e.what());
		return 1;
	}
	std::printf("surface_frames_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
