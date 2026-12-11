#include "Composite/D3D12Compositor.h"

#include "Composite/EngineD3D12.h"
#include "Composite/UiTargetFormat.h"
#include "Core/Log.h"
#include "Input/AbsoluteMouseMapping.h"
#include "Render/SharedFrameConsumer.h"
#include "Surfaces/SurfaceFrames.h"
#include "REL/Utility.h"

#include "Composite/D3D12Prologue.h" 

#include "OverlayVS.h"
#include "OverlayPS.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <mutex>
#include <span>
#include <vector>

#include "Win32Util.h"

namespace OSFUI
{
	namespace
	{

		using osfui::win32::SafeRelease;

		std::atomic<void*> g_overlay{ nullptr };  // D3D12Compositor::Impl*, published once setup succeeds

		using ExecuteCommandListsFn = void (STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
		std::atomic<ExecuteCommandListsFn> g_origExecuteCommandLists{ nullptr };
		constexpr std::size_t kExecuteCommandListsSlot = 10;
		thread_local std::uint32_t g_ignoreCompositorSubmit{ 0 };

		struct DrawResources
		{
			struct OverlayPipeline
			{
				DXGI_FORMAT format{ DXGI_FORMAT_UNKNOWN };
				ID3D12PipelineState* state{ nullptr };
				bool failed{ false };
			};

			ID3D12RootSignature* rootSignature{ nullptr };
			OverlayPipeline pipelines[2]{
				{ DXGI_FORMAT_R8G8B8A8_UNORM },
				{ DXGI_FORMAT_R16G16B16A16_FLOAT },
			};
			ID3D12DescriptorHeap* srvHeap{ nullptr };
			std::uint32_t srvStride{ 0 };
			ID3D12DescriptorHeap* rtvHeap{ nullptr };

			bool Create(ID3D12Device* a_device)
			{
				D3D12_DESCRIPTOR_RANGE range{};
				range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
				range.NumDescriptors = 1;
				range.BaseShaderRegister = 0;
				range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

				D3D12_ROOT_PARAMETER param{};
				param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
				param.DescriptorTable.NumDescriptorRanges = 1;
				param.DescriptorTable.pDescriptorRanges = &range;
				param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

				D3D12_STATIC_SAMPLER_DESC sampler{};
				sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
				sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
				sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
				sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
				sampler.MaxLOD = D3D12_FLOAT32_MAX;
				sampler.ShaderRegister = 0;
				sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

				D3D12_ROOT_SIGNATURE_DESC rsDesc{};
				rsDesc.NumParameters = 1;
				rsDesc.pParameters = &param;
				rsDesc.NumStaticSamplers = 1;
				rsDesc.pStaticSamplers = &sampler;
				rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

				ID3DBlob* rsBlob = nullptr;
				ID3DBlob* rsError = nullptr;
				if (FAILED(::D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &rsError))) {
					REX::ERROR("D3D12Compositor: SerializeRootSignature failed: {}",
						rsError ? static_cast<const char*>(rsError->GetBufferPointer()) : "no message");
					SafeRelease(rsBlob);
					SafeRelease(rsError);
					return false;
				}
				const auto rsHr = a_device->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
					__uuidof(ID3D12RootSignature), reinterpret_cast<void**>(&rootSignature));
				SafeRelease(rsBlob);
				SafeRelease(rsError);
				if (FAILED(rsHr)) {
					REX::ERROR("D3D12Compositor: CreateRootSignature failed");
					return false;
				}

				D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
				srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
				srvDesc.NumDescriptors = SharedRingDesc::kMaxSlots;
				srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
				if (FAILED(a_device->CreateDescriptorHeap(&srvDesc, __uuidof(ID3D12DescriptorHeap),
						reinterpret_cast<void**>(&srvHeap)))) {
					REX::ERROR("D3D12Compositor: CreateDescriptorHeap(SRV) failed");
					return false;
				}
				srvStride = a_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

				D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
				rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
				rtvDesc.NumDescriptors = 1;
				if (FAILED(a_device->CreateDescriptorHeap(&rtvDesc, __uuidof(ID3D12DescriptorHeap),
						reinterpret_cast<void**>(&rtvHeap)))) {
					REX::ERROR("D3D12Compositor: RTV heap creation failed");
					return false;
				}

				return true;
			}

			ID3D12PipelineState* EnsurePipeline(ID3D12Device* a_device, DXGI_FORMAT a_rtvFormat)
			{
				auto* cached = std::ranges::find_if(pipelines,
					[a_rtvFormat](const OverlayPipeline& a_pipeline) {
						return a_pipeline.format == a_rtvFormat;
					});
				if (cached == std::end(pipelines)) {
					return nullptr;
				}
				if (cached->state || cached->failed) {
					return cached->state;
				}

				D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
				desc.pRootSignature = rootSignature;
				desc.VS = { OverlayVS, sizeof(OverlayVS) };
				desc.PS = { OverlayPS, sizeof(OverlayPS) };
				desc.SampleMask = UINT_MAX;
				desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
				desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
				desc.RasterizerState.DepthClipEnable = TRUE;
				desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
				desc.NumRenderTargets = 1;
				desc.RTVFormats[0] = a_rtvFormat;
				desc.SampleDesc.Count = 1;

				// Premultiplied-alpha over, matching Starfield's UI composition.
				auto& rt = desc.BlendState.RenderTarget[0];
				rt.BlendEnable = TRUE;
				rt.SrcBlend = D3D12_BLEND_ONE;
				rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
				rt.BlendOp = D3D12_BLEND_OP_ADD;
				rt.SrcBlendAlpha = D3D12_BLEND_ONE;
				rt.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
				rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
				rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

				if (FAILED(a_device->CreateGraphicsPipelineState(&desc, __uuidof(ID3D12PipelineState),
						reinterpret_cast<void**>(&cached->state)))) {
					REX::ERROR("D3D12Compositor: overlay CreateGraphicsPipelineState failed for {}",
						UiTargetFormat::Name(a_rtvFormat));
					cached->state = nullptr;
					cached->failed = true;
					return nullptr;
				}
				REX::INFO("D3D12Compositor: overlay pipeline ready (premultiplied over, {})",
					UiTargetFormat::Name(a_rtvFormat));
				return cached->state;
			}

			void Release()
			{
				for (auto& pipeline : pipelines) {
					SafeRelease(pipeline.state);
				}
				SafeRelease(rootSignature);
				SafeRelease(srvHeap);
				SafeRelease(rtvHeap);

			}
		};

		struct SharedRingResources
		{
			std::mutex drawMutex;
			ID3D12Resource* slots[SharedRingDesc::kMaxSlots]{};
			ID3D12Resource* uploads[SharedRingDesc::kMaxSlots]{};
			void* uploadMapped[SharedRingDesc::kMaxSlots]{};
			std::uint64_t uploadedSerial[SharedRingDesc::kMaxSlots]{};
			D3D12_PLACED_SUBRESOURCE_FOOTPRINT uploadFootprint{};
			const std::byte* sharedMemoryView{ nullptr };
			std::uint32_t width{ 0 };
			std::uint32_t height{ 0 };
			std::uint32_t rowPitch{ 0 };
			std::uint64_t slotBytes{ 0 };
			ID3D12Fence* produceFence{ nullptr };
			std::uint32_t slotCount{ 0 };
			std::uint64_t activeGeneration{ 0 };

			[[nodiscard]] bool IsSharedMemory() const noexcept { return sharedMemoryView != nullptr; }
			[[nodiscard]] bool IsReady() const noexcept { return slotCount > 0 && (produceFence != nullptr || sharedMemoryView != nullptr); }

			void Release()
			{
				for (std::size_t i = 0; i < SharedRingDesc::kMaxSlots; ++i) {
					if (uploads[i] && uploadMapped[i]) {
						uploads[i]->Unmap(0, nullptr);
						uploadMapped[i] = nullptr;
					}
					SafeRelease(uploads[i]);
					SafeRelease(slots[i]);
					uploadedSerial[i] = 0;
				}
				if (sharedMemoryView) {
					::UnmapViewOfFile(sharedMemoryView);
					sharedMemoryView = nullptr;
				}
				uploadFootprint = {};
				width = height = rowPitch = 0;
				slotBytes = 0;
				SafeRelease(produceFence);
				slotCount = 0;
				activeGeneration = 0;
			}
		};

	}

	struct D3D12Compositor::Impl
	{
		EngineD3D12   engine{};
		std::shared_ptr<SharedFrameConsumer> frames;

		bool setupAttempted{ false };
		bool setupOk{ false };

		DrawResources draw;
		SharedRingResources sharedRing;
		// Fence values from different queues cannot be compared.
		struct QueueTimeline
		{
			ID3D12CommandQueue* queue;
			ID3D12Fence* fence;
			std::uint64_t nextValue{ 1 };
			std::uint64_t outstanding{ 0 }, retired{ 0 };
		};
		std::mutex timelineMutex;
		std::vector<QueueTimeline> timelines;
		std::atomic_bool hasOutstandingSignals{ false };
		bool completionFailureLogged{ false }; // timelineMutex


		bool overlayDrawLogged{ false };  // guarded by sharedRing.drawMutex

		// Each source owns its descriptors: another source can start while commands that
		// reference the previous source's heap are still recorded or executing.
		struct SurfaceDrawResources
		{
			struct Srv
			{
				ID3D12Resource* texture{ nullptr };
				std::uint64_t generation{ 0 };
			};
			explicit SurfaceDrawResources(std::shared_ptr<SurfaceFrames> a_frames) :
				frames(std::move(a_frames)) {}
			~SurfaceDrawResources()
			{
				// A failed completion signal must pin descriptors as well as frame resources.
				if (!retainedForReads) SafeRelease(heap);
			}
			bool EnsureHeap(ID3D12Device* a_device)
			{
				if (heap) return true;
				if (failed) return false;
				D3D12_DESCRIPTOR_HEAP_DESC desc{};
				desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
				desc.NumDescriptors = SharedRingDesc::kMaxSlots;
				desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
				if (FAILED(a_device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)))) {
					failed = true;
					REX::ERROR("D3D12Compositor: fullscreen SRV heap creation failed");
					return false;
				}
				return true;
			}
			std::shared_ptr<SurfaceFrames> frames;
			ID3D12DescriptorHeap* heap{ nullptr };
			std::array<Srv, SharedRingDesc::kMaxSlots> srvs{};
			bool failed{ false };
			bool retainedForReads{ false }; // timelineMutex; still true at unsafe teardown
		};
		// Active source/descriptors are guarded by sharedRing.drawMutex. The reader list
		// retains both until their GPU reads finish and is guarded by timelineMutex.
		std::shared_ptr<SurfaceDrawResources> fullscreen;
		SurfaceFrames* requestedFullscreen{ nullptr }; // tick-thread identity, owned by fullscreen while attached
		bool overlayVisible{ false }; // tick thread
		std::atomic_bool drawRequested{ false };
		std::vector<std::shared_ptr<SurfaceDrawResources>> surfaceReaders;
		std::atomic_bool hasSurfaceReaders{ false };
		bool fullscreenDrawLogged{ false }; // guarded by sharedRing.drawMutex

		~Impl()
		{
			g_overlay.store(nullptr, std::memory_order_release);
			PollCompletions();
			if (frames->HasReads() || !surfaceReaders.empty()) {
				REX::ERROR("D3D12Compositor: retaining GPU resources because overlay reads have not completed");
				return;
			}
			sharedRing.Release();
			draw.Release();
			for (auto& timeline : timelines) {
				SafeRelease(timeline.fence);
				SafeRelease(timeline.queue);
			}
			SafeRelease(engine.directQueue);
			SafeRelease(engine.device);
		}

		void PollCompletions()
		{
			if (!hasOutstandingSignals.load(std::memory_order_acquire) && !hasSurfaceReaders.load(std::memory_order_acquire)) return;
			std::scoped_lock lock(timelineMutex);
			PollCompletionsLocked();
		}

		void PollCompletionsLocked()
		{
			bool outstanding = false;
			for (auto& timeline : timelines) {
				if (!timeline.outstanding) continue;
				const auto completed = timeline.fence->GetCompletedValue();
				if (completed == UINT64_MAX) {
					// Device loss is terminal for this fence and proves no read completed.
					timeline.outstanding = 0;
					continue;
				}
				if (completed >= timeline.outstanding) timeline.outstanding = 0;
				else outstanding = true;
				if (completed <= timeline.retired) continue;
				timeline.retired = completed;
				frames->Completed(reinterpret_cast<std::uintptr_t>(timeline.queue), completed);
				for (const auto& reader : surfaceReaders) {
					reader->frames->Consumer()->Completed(reinterpret_cast<std::uintptr_t>(timeline.queue), completed);
				}
			}
			hasOutstandingSignals.store(outstanding, std::memory_order_release);
			// A reader stays until its reads finish; drawing re-adds the active source.
			std::erase_if(surfaceReaders, [](const auto& a_reader) {
				if (a_reader->frames->Consumer()->HasReads()) return false;
				a_reader->retainedForReads = false;
				return true;
			});
			hasSurfaceReaders.store(!surfaceReaders.empty(), std::memory_order_release);
		}

		void OnExecuted(ID3D12CommandQueue* a_queue, UINT a_count, ID3D12CommandList* const* a_lists)
		{
			if (!a_queue || !a_lists || !a_count) return;
			if (g_ignoreCompositorSubmit != 0) return;
			if (!frames->HasRecorded() && !hasSurfaceReaders.load(std::memory_order_acquire)) return;
			// Convert once so lookup and submit each take the consumer lock once per batch.
			constexpr UINT kInlineLists = 32;
			std::array<std::uintptr_t, kInlineLists> inlineLists;
			std::vector<std::uintptr_t> spilledLists;
			std::span<std::uintptr_t> lists;
			if (a_count <= kInlineLists) {
				lists = { inlineLists.data(), a_count };
			} else {
				spilledLists.resize(a_count);
				lists = spilledLists;
			}
			std::ranges::transform(std::span{ a_lists, a_count }, lists.begin(), [](ID3D12CommandList* a_list) { return reinterpret_cast<std::uintptr_t>(a_list); });

			std::scoped_lock lock(timelineMutex);
			// Also retire completed reads while the tick thread is stalled.
			PollCompletionsLocked();
			const bool overlayRead = frames->HasRecorded(lists);
			std::vector<SharedFrameConsumer*> surfaceReads;
			for (const auto& reader : surfaceReaders) {
				if (reader->frames->Consumer()->HasRecorded(lists)) surfaceReads.push_back(reader->frames->Consumer().get());
			}
			if (!overlayRead && surfaceReads.empty()) return;
			auto timeline = std::ranges::find_if(timelines, [a_queue](const QueueTimeline& a_value) { return a_value.queue == a_queue; });
			HRESULT hr = S_OK;
			if (timeline == timelines.end()) {
				ID3D12Fence* fence = nullptr;
				hr = engine.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
				if (SUCCEEDED(hr)) {
					timelines.push_back({ a_queue, fence });
					a_queue->AddRef();
					timeline = std::prev(timelines.end());
				}
			}
			std::uint64_t value = 0;
			if (SUCCEEDED(hr)) {
				value = timeline->nextValue++;
				hr = a_queue->Signal(timeline->fence, value);
				if (SUCCEEDED(hr)) {
					timeline->outstanding = value;
					hasOutstandingSignals.store(true, std::memory_order_release);
				}
			}
			if (FAILED(hr) && !completionFailureLogged) {
				completionFailureLogged = true;
				REX::ERROR("D3D12Compositor: GPU completion signal failed (hr=0x{:08X}); affected slots remain reserved", static_cast<std::uint32_t>(hr));
			}
			const auto queueId = SUCCEEDED(hr) ? reinterpret_cast<std::uintptr_t>(a_queue) : 0;
			if (overlayRead) frames->Submitted(lists, queueId, value);
			for (auto* consumer : surfaceReads) consumer->Submitted(lists, queueId, value);
		}

		static void STDMETHODCALLTYPE ExecuteCommandListsThunk(ID3D12CommandQueue* a_queue, const UINT a_count, ID3D12CommandList* const* a_lists) noexcept
		{
			if (const auto original = g_origExecuteCommandLists.load(std::memory_order_acquire)) {
				original(a_queue, a_count, a_lists);
			}
			if (auto* self = static_cast<Impl*>(g_overlay.load(std::memory_order_acquire))) {
				self->OnExecuted(a_queue, a_count, a_lists);
			}
		}

		[[nodiscard]] bool InstallQueueHook()
		{
			auto** vtable = *reinterpret_cast<void***>(engine.directQueue);
			auto** slot = &vtable[kExecuteCommandListsSlot];
			g_origExecuteCommandLists.store(reinterpret_cast<ExecuteCommandListsFn>(*slot), std::memory_order_release);
			if (!REL::WriteSafeData(slot, reinterpret_cast<void*>(&ExecuteCommandListsThunk))) {
				REX::ERROR("D3D12Compositor: could not write the command-queue vtable slot; overlay disabled");
				return false;
			}
			return true;
		}

		// Tick thread. Lock drawing while replacing SRVs; keep old textures until all GPU reads finish.
		void EnsureSharedRing()
		{
			std::scoped_lock ring(sharedRing.drawMutex);
			auto announced = frames->TakeRingIfIdle();
			if (!announced) return;
			auto pending = *announced;
			sharedRing.Release();

			auto* dev = engine.device;
			bool ok = pending.slotCount > 0 && pending.slotCount <= SharedRingDesc::kMaxSlots;
			HRESULT openHr = ok ? S_OK : E_INVALIDARG;
			const char* openObject = "ring metadata";
			int openSlot = -1;
			const bool isSharedMemory = pending.IsSharedMemory();
			if (ok && isSharedMemory) {
				ok = pending.HasValidSharedMemoryLayout();
				if (!ok) openHr = E_INVALIDARG;
				if (ok) {
					openObject = "shared-memory view";
					const auto totalBytes = static_cast<SIZE_T>(pending.slotBytes * pending.slotCount);
					void* view = ::MapViewOfFile(pending.sharedMemory, FILE_MAP_READ, 0, 0, totalBytes);
					if (!view) {
						openHr = HRESULT_FROM_WIN32(::GetLastError());
						ok = false;
					} else {
						sharedRing.sharedMemoryView = static_cast<const std::byte*>(view);
						sharedRing.width = pending.width;
						sharedRing.height = pending.height;
						sharedRing.rowPitch = pending.rowPitch;
						sharedRing.slotBytes = pending.slotBytes;
					}
				}
				SharedFrameConsumer::CloseHandles(pending);
				if (ok) {
					D3D12_HEAP_PROPERTIES defaultHeap{};
					defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
					defaultHeap.CreationNodeMask = defaultHeap.VisibleNodeMask = 1;
					D3D12_RESOURCE_DESC texDesc{};
					texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
					texDesc.Width = pending.width;
					texDesc.Height = pending.height;
					texDesc.DepthOrArraySize = 1;
					texDesc.MipLevels = 1;
					texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
					texDesc.SampleDesc.Count = 1;

					UINT64 uploadBytes = 0;
					dev->GetCopyableFootprints(&texDesc, 0, 1, 0, &sharedRing.uploadFootprint, nullptr, nullptr, &uploadBytes);
					const std::uint64_t minRowBytes = static_cast<std::uint64_t>(pending.width) * 4u;
					const std::uint64_t requiredRowSpan =
						static_cast<std::uint64_t>(pending.height - 1u) * sharedRing.uploadFootprint.Footprint.RowPitch + minRowBytes;
					if (uploadBytes == 0 || uploadBytes == UINT64_MAX ||
						sharedRing.uploadFootprint.Footprint.RowPitch < minRowBytes ||
						sharedRing.uploadFootprint.Offset > uploadBytes ||
						uploadBytes - sharedRing.uploadFootprint.Offset < requiredRowSpan) {
						openObject = "upload footprint";
						openHr = E_FAIL;
						ok = false;
					}
					D3D12_HEAP_PROPERTIES uploadHeap{};
					uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
					uploadHeap.CreationNodeMask = uploadHeap.VisibleNodeMask = 1;
					D3D12_RESOURCE_DESC bufDesc{};
					bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
					bufDesc.Width = uploadBytes;
					bufDesc.Height = 1;
					bufDesc.DepthOrArraySize = 1;
					bufDesc.MipLevels = 1;
					bufDesc.SampleDesc.Count = 1;
					bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
					const D3D12_RANGE noReads{ 0, 0 };

					for (std::size_t i = 0; ok && i < pending.slotCount; ++i) {
						openSlot = static_cast<int>(i);
						openObject = "local texture";
						openHr = dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
							D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
							__uuidof(ID3D12Resource), reinterpret_cast<void**>(&sharedRing.slots[i]));
						ok = SUCCEEDED(openHr);
						if (!ok) break;
						openObject = "upload buffer";
						openHr = dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
							D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
							__uuidof(ID3D12Resource), reinterpret_cast<void**>(&sharedRing.uploads[i]));
						ok = SUCCEEDED(openHr);
						if (!ok) break;
						openObject = "upload buffer map";
						openHr = sharedRing.uploads[i]->Map(0, &noReads, &sharedRing.uploadMapped[i]);
						ok = SUCCEEDED(openHr) && sharedRing.uploadMapped[i] != nullptr;
					}
				}
				if (!ok) {
					REX::ERROR("D3D12Compositor: shared-memory ring setup failed for {} (slot {}, hr=0x{:08X})",
						openObject, openSlot, static_cast<std::uint32_t>(openHr));
					sharedRing.Release();
					return;
				}
			} else {
				for (std::size_t i = 0; ok && i < pending.slotCount; ++i) {
					openObject = "texture";
					openSlot = static_cast<int>(i);
					if (!pending.slotHandles[i]) {
						openHr = E_HANDLE;
						ok = false;
					} else {
						openHr = dev->OpenSharedHandle(pending.slotHandles[i], __uuidof(ID3D12Resource), reinterpret_cast<void**>(&sharedRing.slots[i]));
						ok = SUCCEEDED(openHr);
					}
				}
				if (ok) {
					openObject = "produce fence";
					openSlot = -1;
					openHr = pending.produceFence ? dev->OpenSharedHandle(pending.produceFence, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&sharedRing.produceFence)) : E_HANDLE;
					ok = SUCCEEDED(openHr);
				}
				SharedFrameConsumer::CloseHandles(pending);
				if (!ok) {
					const auto gameLuid = dev->GetAdapterLuid();
					REX::ERROR("D3D12Compositor: OpenSharedHandle failed for {} (slot {}, hr=0x{:08X}); game adapter LUID 0x{:08X}:0x{:08X}, browser-host adapter LUID 0x{:08X}:0x{:08X}", openObject, openSlot, static_cast<std::uint32_t>(openHr), static_cast<std::uint32_t>(gameLuid.HighPart), gameLuid.LowPart, pending.adapterLuidHigh, pending.adapterLuidLow);
					sharedRing.Release();
					return;
				}
			}
			sharedRing.slotCount = pending.slotCount;
			for (std::uint32_t i = 0; i < sharedRing.slotCount; ++i) {
				D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
				srv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
				srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
				srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
				srv.Texture2D.MipLevels = 1;
				const D3D12_CPU_DESCRIPTOR_HANDLE handle{
					draw.srvHeap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(i) * draw.srvStride
				};
				dev->CreateShaderResourceView(sharedRing.slots[i], &srv, handle);
			}
			sharedRing.activeGeneration = pending.generation;
			REX::INFO("D3D12Compositor: {} ring adopted ({}x{}, {} slots, generation {})",
				isSharedMemory ? "shared-memory" : "shared", pending.width, pending.height, sharedRing.slotCount, pending.generation);
		}

		// sharedRing.drawMutex held. Copies newly published shared-memory pixels into this slot's local texture.
		void UploadSharedMemorySlot(ID3D12GraphicsCommandList* a_list, std::uint32_t a_slot, std::uint64_t a_serial)
		{
			const auto* src = sharedRing.sharedMemoryView +
				static_cast<std::size_t>(a_slot) * static_cast<std::size_t>(sharedRing.slotBytes);
			auto* dst = static_cast<std::byte*>(sharedRing.uploadMapped[a_slot]) + sharedRing.uploadFootprint.Offset;
			const auto dstPitch = sharedRing.uploadFootprint.Footprint.RowPitch;
			const auto srcPitch = sharedRing.rowPitch;
			const auto copyRowBytes = static_cast<std::size_t>(sharedRing.width) * 4u;
			if (srcPitch == dstPitch) {
				// GetCopyableFootprints omits trailing alignment padding after the final row.
				const auto totalCopyBytes = static_cast<std::size_t>(sharedRing.height - 1u) * dstPitch + copyRowBytes;
				std::memcpy(dst, src, totalCopyBytes);
			} else {
				for (std::uint32_t y = 0; y < sharedRing.height; ++y) {
					std::memcpy(dst + static_cast<std::size_t>(y) * dstPitch,
						src + static_cast<std::size_t>(y) * srcPitch, copyRowBytes);
				}
			}
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Transition = {
				sharedRing.slots[a_slot], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
				D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST
			};
			a_list->ResourceBarrier(1, &barrier);
			D3D12_TEXTURE_COPY_LOCATION copyDst{};
			copyDst.pResource = sharedRing.slots[a_slot];
			copyDst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			copyDst.SubresourceIndex = 0;
			D3D12_TEXTURE_COPY_LOCATION copySrc{};
			copySrc.pResource = sharedRing.uploads[a_slot];
			copySrc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
			copySrc.PlacedFootprint = sharedRing.uploadFootprint;
			a_list->CopyTextureRegion(&copyDst, 0, 0, 0, &copySrc, nullptr);
			std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
			a_list->ResourceBarrier(1, &barrier);
			sharedRing.uploadedSerial[a_slot] = a_serial;
		}

		// Tick thread.
		void EnsureSetup()
		{
			if (setupAttempted) {
				return;
			}
			setupAttempted = true;

			engine = LocateEngineD3D12();
			if (!engine) {
				REX::ERROR("D3D12Compositor: could not locate the engine device/queue; overlay disabled");
				return;
			}

			if (!draw.Create(engine.device)) {
				REX::ERROR("D3D12Compositor: setup failed; overlay disabled this session");
				return;
			}

			// Both formats are known before the render pass. A failed format leaves the other usable.
			for (const auto& pipeline : draw.pipelines) draw.EnsurePipeline(engine.device, pipeline.format);

			if (!InstallQueueHook()) {
				REX::ERROR("D3D12Compositor: setup failed; overlay disabled this session");
				return;
			}
			setupOk = true;
			// No completion signals are needed until drawing starts.
			g_overlay.store(this, std::memory_order_release);
			REX::INFO("D3D12Compositor: UI-pass overlay armed (no IDXGISwapChain::Present hook)");
		}

		// Call after ScaleformEnd, before the target transitions. Replaces RT, viewport and scissor.
		[[nodiscard]] bool RecordOverlay(ID3D12GraphicsCommandList* a_list, ID3D12Resource* a_buffer, const D3D12_RESOURCE_DESC& desc)
		{
			if (!setupOk || !draw.rtvHeap || !a_buffer) {
				return false;
			}

			std::scoped_lock ring(sharedRing.drawMutex);
			if (fullscreen) return RecordFullscreen(a_list, a_buffer, desc);
			if (!sharedRing.IsReady()) return false;
			const auto produced = sharedRing.produceFence ? sharedRing.produceFence->GetCompletedValue() : SharedRingDesc::kSharedMemoryProduced;
			if (produced == UINT64_MAX) return false;
			const auto rtvFormat = UiTargetFormat::ResolveRtv(desc.Format);
			auto* pso = draw.EnsurePipeline(engine.device, rtvFormat);
			if (!pso) return false;
			const auto frame = frames->Record(reinterpret_cast<std::uintptr_t>(a_list), sharedRing.activeGeneration, produced);
			if (!frame) return false;
			const auto ringSlot = frame->sharedSlot;
			const auto serial = frame->frameIndex;
			if (sharedRing.IsSharedMemory() && sharedRing.uploadedSerial[ringSlot] != serial) {
				UploadSharedMemorySlot(a_list, ringSlot, serial);
			}

			const D3D12_CPU_DESCRIPTOR_HANDLE rtv = draw.rtvHeap->GetCPUDescriptorHandleForHeapStart();
			D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
			rtvDesc.Format = rtvFormat;
			rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
			engine.device->CreateRenderTargetView(a_buffer, &rtvDesc, rtv);

			ID3D12DescriptorHeap* heaps[]{ draw.srvHeap };
			a_list->SetDescriptorHeaps(1, heaps);
			a_list->SetGraphicsRootSignature(draw.rootSignature);
			const D3D12_GPU_DESCRIPTOR_HANDLE srv{
				draw.srvHeap->GetGPUDescriptorHandleForHeapStart().ptr +
				static_cast<UINT64>(ringSlot) * draw.srvStride
			};
			a_list->SetGraphicsRootDescriptorTable(0, srv);

			const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0.0f, 1.0f };
			const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(desc.Width), static_cast<LONG>(desc.Height) };
			a_list->RSSetViewports(1, &vp);
			a_list->RSSetScissorRects(1, &scissor);
			a_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
			a_list->SetPipelineState(pso);
			a_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			a_list->DrawInstanced(3, 1, 0, 0);

			if (!overlayDrawLogged) {
				overlayDrawLogged = true;
				REX::INFO("D3D12Compositor: FIRST UI-PASS OVERLAY DRAW (ring slot {} serial {} -> {}x{} {} selected UI target 0x{:X})",
					ringSlot, serial, static_cast<std::uint64_t>(desc.Width), desc.Height, UiTargetFormat::Name(rtvFormat), reinterpret_cast<std::uintptr_t>(a_buffer));
			}
			return true;
		}

		// sharedRing.drawMutex held. Covers the UI target with black, then draws the surface's latest
		// frame letterboxed. Black alone until the surface has a frame, so the world never shows through.
		[[nodiscard]] bool RecordFullscreen(ID3D12GraphicsCommandList* a_list, ID3D12Resource* a_buffer, const D3D12_RESOURCE_DESC& a_desc)
		{
			const auto rtvFormat = UiTargetFormat::ResolveRtv(a_desc.Format);
			auto* pso = draw.EnsurePipeline(engine.device, rtvFormat);
			if (!pso) return false;
			// Allocate before reserving a frame so failure leaves no unsubmitted read behind.
			const auto frame = fullscreen->EnsureHeap(engine.device) ?
				fullscreen->frames->RecordDraw(a_list, engine.device) : std::nullopt;
			if (frame) {
				std::scoped_lock lock(timelineMutex);
				if (std::ranges::find(surfaceReaders, fullscreen) == surfaceReaders.end()) surfaceReaders.push_back(fullscreen);
				fullscreen->retainedForReads = true;
				hasSurfaceReaders.store(true, std::memory_order_release);
			}

			const D3D12_CPU_DESCRIPTOR_HANDLE rtv = draw.rtvHeap->GetCPUDescriptorHandleForHeapStart();
			D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
			rtvDesc.Format = rtvFormat;
			rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
			engine.device->CreateRenderTargetView(a_buffer, &rtvDesc, rtv);
			constexpr float kBlack[4]{ 0.0f, 0.0f, 0.0f, 1.0f };
			a_list->ClearRenderTargetView(rtv, kBlack, 0, nullptr);
			if (!frame) return true;

			const auto index = frame->slot;
			auto& cached = fullscreen->srvs[index];
			if (cached.texture != frame->texture || cached.generation != frame->generation) {
				// A new ring generation is adopted only after every read of the old one completed.
				D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
				srv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
				srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
				srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
				srv.Texture2D.MipLevels = 1;
				const D3D12_CPU_DESCRIPTOR_HANDLE handle{
					fullscreen->heap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(index) * draw.srvStride
				};
				engine.device->CreateShaderResourceView(frame->texture, &srv, handle);
				cached = { frame->texture, frame->generation };
			}

			ID3D12DescriptorHeap* heaps[]{ fullscreen->heap };
			a_list->SetDescriptorHeaps(1, heaps);
			a_list->SetGraphicsRootSignature(draw.rootSignature);
			const D3D12_GPU_DESCRIPTOR_HANDLE srv{
				fullscreen->heap->GetGPUDescriptorHandleForHeapStart().ptr + static_cast<UINT64>(index) * draw.srvStride
			};
			a_list->SetGraphicsRootDescriptorTable(0, srv);

			const auto fit = FitCentered(static_cast<float>(a_desc.Width), static_cast<float>(a_desc.Height), frame->width, frame->height);
			const D3D12_VIEWPORT vp{ fit.x, fit.y, frame->width * fit.scale, frame->height * fit.scale, 0.0f, 1.0f };
			const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(a_desc.Width), static_cast<LONG>(a_desc.Height) };
			a_list->RSSetViewports(1, &vp);
			a_list->RSSetScissorRects(1, &scissor);
			a_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
			a_list->SetPipelineState(pso);
			a_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			a_list->DrawInstanced(3, 1, 0, 0);

			if (!fullscreenDrawLogged) {
				fullscreenDrawLogged = true;
				REX::INFO("D3D12Compositor: first fullscreen surface draw ({}x{} -> {}x{} {}, scale {:.3f})",
					frame->width, frame->height, static_cast<std::uint64_t>(a_desc.Width), a_desc.Height, UiTargetFormat::Name(rtvFormat), fit.scale);
			}
			return true;
		}
	};

	D3D12Compositor::D3D12Compositor(std::shared_ptr<SharedFrameConsumer> a_frames) :
		m_impl(std::make_unique<Impl>())
	{
		m_impl->frames = std::move(a_frames);
	}
	D3D12Compositor::~D3D12Compositor() = default;

	void D3D12Compositor::Update()
	{
		m_impl->PollCompletions();
		const bool pendingRing = m_impl->frames->HasPendingRing();
		if (!pendingRing && !m_impl->requestedFullscreen) return;
		m_impl->EnsureSetup();
		if (pendingRing && m_impl->setupOk) m_impl->EnsureSharedRing();
	}

	void D3D12Compositor::SetFullscreenSource(std::shared_ptr<SurfaceFrames> a_source)
	{
		// Only this thread changes the source. Steady fullscreen and hidden ticks can
		// both skip the mutex held by the render thread while it records commands.
		if (m_impl->requestedFullscreen == a_source.get()) return;
		std::scoped_lock ring(m_impl->sharedRing.drawMutex);
		if (a_source) {
			// Reopening a source whose previous draw is still in flight can reuse its heap.
			std::scoped_lock lock(m_impl->timelineMutex);
			const auto existing = std::ranges::find_if(m_impl->surfaceReaders,
				[&](const auto& reader) { return reader->frames == a_source; });
			m_impl->fullscreen = existing != m_impl->surfaceReaders.end() ? *existing :
				std::make_shared<Impl::SurfaceDrawResources>(std::move(a_source));
		} else {
			m_impl->fullscreen.reset();
		}
		m_impl->requestedFullscreen = m_impl->fullscreen ? m_impl->fullscreen->frames.get() : nullptr;
		m_impl->drawRequested.store(m_impl->overlayVisible || m_impl->requestedFullscreen, std::memory_order_release);
		REX::INFO("D3D12Compositor: fullscreen surface {}", m_impl->fullscreen ? "attached" : "detached");
	}

	bool OverlayDrawRequested()
	{
		auto* self = static_cast<D3D12Compositor::Impl*>(g_overlay.load(std::memory_order_acquire));
		return self && self->drawRequested.load(std::memory_order_acquire);
	}

	bool RecordOverlayIntoRenderTarget(ID3D12GraphicsCommandList* a_list, ID3D12Resource* a_buffer, const D3D12_RESOURCE_DESC& a_desc)
	{
		auto* self = static_cast<D3D12Compositor::Impl*>(g_overlay.load(std::memory_order_acquire));
		return self && a_list && a_buffer && self->RecordOverlay(a_list, a_buffer, a_desc);
	}

	ScopedIgnoreCompositorSubmit::ScopedIgnoreCompositorSubmit() noexcept
	{
		++g_ignoreCompositorSubmit;
	}

	ScopedIgnoreCompositorSubmit::~ScopedIgnoreCompositorSubmit() noexcept
	{
		--g_ignoreCompositorSubmit;
	}

	void D3D12Compositor::SetVisible(bool a_visible)
	{
		m_impl->frames->SetVisible(a_visible);
		m_impl->overlayVisible = a_visible;
		m_impl->drawRequested.store(a_visible || m_impl->requestedFullscreen, std::memory_order_release);
	}

	bool D3D12Compositor::PreparedFrameReady(std::uint32_t a_width, std::uint32_t a_height) const
	{
		if (!m_impl->setupOk) return false;
		std::scoped_lock lock(m_impl->sharedRing.drawMutex);
		const auto& ring = m_impl->sharedRing;
		if (!ring.IsReady()) return false;
		const auto produced = ring.produceFence ? ring.produceFence->GetCompletedValue() : SharedRingDesc::kSharedMemoryProduced;
		return m_impl->frames->PreparationReady(ring.activeGeneration, produced, a_width, a_height);
	}
}
