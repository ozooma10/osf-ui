#include "World/WorldTexture.h"
#include "World/EngineTextureIdentity.h"
#include "World/WorldAssets.h"

#include "Composite/D3D12Prologue.h"
#include "Composite/EngineD3D12.h"
#include "Core/Log.h"
#include "REL/Utility.h"
#include "Win32Util.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <ranges>
#include <unordered_map>

namespace OSFUI::WorldTexture
{
	namespace
	{
		using osfui::win32::SafeRelease;
		using CreateSrvFn = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
		using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
		constexpr std::size_t kCreateSrvSlot = 18;
		constexpr std::size_t kExecuteSlot = 10;
		constexpr auto        kShaderState = static_cast<D3D12_RESOURCE_STATES>(
			static_cast<unsigned>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) | static_cast<unsigned>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
		constexpr auto           kFenceFailure = (std::numeric_limits<std::uint64_t>::max)();
		// Bound views keep their browser through brief engine texture reloads.
		constexpr auto           kFeedGrace = std::chrono::seconds(10);
		std::atomic<CreateSrvFn> g_createSrv{ nullptr };
		std::atomic<ExecuteFn>   g_execute{ nullptr };
		// Set lock-free when an output loses its last engine owner; it then needs a retirement fence.
		std::atomic<bool>        g_ownerReleased{ false };

		// Total output textures; each 1080p view is about 8 MiB. Demand loss releases outputs.
		constexpr std::uint64_t kOutputCapBytes = 256ull * 1024 * 1024;

		struct MemoryAccounting
		{
			std::atomic<std::uint64_t> resident{ 0 };
		};

		struct Output
		{
			ID3D12Resource*            texture{ nullptr };
			MemoryAccounting*          accounting{ nullptr };
			std::uint64_t              bytes{ 0 };
			std::uint64_t              generation{ 0 };
			std::uint64_t              retirementFence{ 0 };
			std::atomic<std::uint32_t> engineOwners{ 0 };
			~Output()
			{
				SafeRelease(texture);
				if (accounting)
					accounting->resident.fetch_sub(bytes);
			}
		};

		// Engine resource -> lease -> output. There is intentionally no pointer
		// back to the engine resource: this does not pin engine streaming or
		// form a reference cycle. Submitted copies independently pin Output.
		constexpr GUID kOutputLeaseGuid{ 0x0d52d6ed, 0x9a34, 0x4978, { 0x82, 0x73, 0x14, 0x7a, 0x5e, 0x2b, 0xb9, 0xf1 } };
		class OutputLease final : public IUnknown
		{
		public:
			OutputLease(std::shared_ptr<Output> value, WorldAssets::Key key, std::size_t index) : output(std::move(value)), asset(key), surface(index)
			{
				output->engineOwners.fetch_add(1);
				output->retirementFence = 0;
			}
			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override
			{
				if (!result)
					return E_POINTER;
				*result = nullptr;
				if (iid != __uuidof(IUnknown))
					return E_NOINTERFACE;
				*result = static_cast<IUnknown*>(this);
				AddRef();
				return S_OK;
			}
			ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
			ULONG STDMETHODCALLTYPE Release() override
			{
				const auto remaining = --references;
				if (!remaining) {
					const auto owners = output->engineOwners.fetch_sub(1) - 1;
					if (!owners)
						g_ownerReleased.store(true);
					REX::INFO("WorldTexture: asset {:08X}:{:08X}:{:08X} engine resource retired (output {}, owners {})",
						asset.file, asset.extension, asset.directory, output->generation, owners);
					delete this;
				}
				return remaining;
			}
			std::shared_ptr<Output> output;
			WorldAssets::Key        asset;
			std::size_t             surface;

		private:
			std::atomic<ULONG> references{ 1 };
		};

		struct Surface
		{
			SurfaceDesc             view;
			std::shared_ptr<Output> output;
			bool                    evictRequested{ false };
			API::Surfaces::Handle feed{};
            bool demanded{}; // bound and the engine holds the material
            bool feedFailed{}; // current SurfaceFrames lease failed; release once idle
            std::chrono::steady_clock::time_point residentAt; // last tick with demand
		};

		struct Initialization
		{
			ID3D12CommandAllocator*    allocator{ nullptr };
			ID3D12GraphicsCommandList* list{ nullptr };
			ID3D12Resource*            upload{ nullptr };
			std::shared_ptr<Output>    output;
			std::uint64_t              completion{ kFenceFailure };
			~Initialization()
			{
				SafeRelease(list);
				SafeRelease(allocator);
				SafeRelease(upload);
			}
		};

		struct AssetHash
		{
			std::size_t operator()(const WorldAssets::Key& key) const noexcept
			{
				// All registered placeholders are DDS; both other CRCs vary by feed.
				return (static_cast<std::uint64_t>(key.directory) << 32) | key.file;
			}
		};

		struct State
		{
			std::mutex                                   mutex;
			std::mutex                                   queueMutex;
			std::vector<Surface>                         surfaces;
			std::unordered_map<WorldAssets::Key, std::size_t, AssetHash> assetIndex; // immutable after Configure
			MemoryAccounting                             memory;
			std::uint64_t                                nextOutput{ 1 };
			std::size_t                                  count{ 0 };
			EngineD3D12                                  engine;
			ID3D12Fence*                                 completionFence{ nullptr };
			API::Surfaces::IService* service{};
			std::vector<std::unique_ptr<Initialization>> initializations;
			std::uint64_t                                nextCompletion{ 1 };
			bool                                         hooksAttempted{ false };
			std::atomic<bool>                            enabled{ false };
			std::atomic<bool>                            installed{ false };
			// Only a scheduled feed/maintenance poll or an owner release needs the hooks.
			std::atomic<bool>                            feedActive{ false };
			std::atomic<bool>                            feedPollPending{ false };
			std::atomic<bool>                            maintenancePending{ false };
			std::atomic<bool>                            maintenancePollPending{ false };
			bool                                         gpuFailed{ false };
		};

		State& GetState()
		{
			// Engine descriptors and hooks may be used during teardown. Reclaiming
			// these resources at DLL static destruction would invalidate them.
			static auto* state = new State;
			return *state;
		}

		// Run with mutex held. Work = pending initialization, a copy to feed, or an output whose
		// engine owners are gone (retirement fence and eviction). Owners dropping to zero later is
		// signalled through g_ownerReleased, which the lock-free check also reads.
		void RefreshWork(State& state)
		{
			bool maintenance = !state.initializations.empty();
			bool feed = false;
			for (const auto& surface : state.surfaces) {
				if (!surface.output) continue;
				if (surface.output->engineOwners.load())
					feed |= surface.feed && surface.demanded && !surface.feedFailed;
				else
					maintenance |= !surface.output->retirementFence || surface.evictRequested;
			}
			state.feedActive = !state.gpuFailed && feed;
			state.maintenancePending = !state.gpuFailed && maintenance;
			if (!state.feedActive) state.feedPollPending = false;
			if (!state.maintenancePending) state.maintenancePollPending = false;
		}

		bool PlainTexture(const D3D12_RESOURCE_DESC& a_desc)
		{
			return a_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
			       a_desc.DepthOrArraySize == 1 && a_desc.MipLevels == 1 &&
			       a_desc.SampleDesc.Count == 1 && a_desc.SampleDesc.Quality == 0;
		}

		bool Placeholder(const D3D12_RESOURCE_DESC& a_desc)
		{
			return PlainTexture(a_desc) && a_desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS &&
			       a_desc.Flags == D3D12_RESOURCE_FLAG_NONE && a_desc.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN;
		}

		bool PlainSrv(const D3D12_SHADER_RESOURCE_VIEW_DESC* a_desc)
		{
			return a_desc && a_desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE2D &&
			       (a_desc->Format == DXGI_FORMAT_B8G8R8A8_UNORM || a_desc->Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) &&
			       a_desc->Texture2D.MostDetailedMip == 0 &&
			       (a_desc->Texture2D.MipLevels == 1 || a_desc->Texture2D.MipLevels == UINT_MAX) &&
			       a_desc->Texture2D.PlaneSlice == 0 && a_desc->Texture2D.ResourceMinLODClamp == 0.0f;
		}

		std::shared_ptr<Output> AllocateOutput(State& state, std::size_t index);

		void STDMETHODCALLTYPE CreateSrvThunk(ID3D12Device* device, ID3D12Resource* resource,
			const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle)
		{
			const auto original = g_createSrv.load(std::memory_order_acquire);
			if (!original)
				return;
			auto& state = GetState();
			if (!resource || !PlainSrv(desc) || device != state.engine.device || !state.installed) {
				original(device, resource, desc, handle);
				return;
			}
			// Check the immutable catalog before locking. An unrecognized (or unnamed)
			// asset can still have a lease from an earlier descriptor for this resource.
			const auto asset = EngineTextureIdentity::CurrentAsset();
			const auto registered = asset ? state.assetIndex.find(*asset) : state.assetIndex.end();
			UINT       leaseBytes = 0;
			if (registered == state.assetIndex.end() && FAILED(resource->GetPrivateData(kOutputLeaseGuid, &leaseBytes, nullptr))) {
				original(device, resource, desc, handle);
				return;
			}
			// Both locks follow the queue -> state order used by ExecuteThunk.
			// Initialization is ordered before any descriptor can expose Output.
			std::scoped_lock queueLock(state.queueMutex);
			std::scoped_lock lock(state.mutex);
			OutputLease*     lease = nullptr;
			UINT             bytes = sizeof(lease);
			resource->GetPrivateData(kOutputLeaseGuid, &bytes, &lease);
			if (lease && asset && lease->asset != *asset) {
				REX::ERROR("WorldTexture: resource reused for a different asset; refusing conflicting binding");
				lease->Release();
				original(device, resource, desc, handle);
				return;
			}
			if (!lease && registered != state.assetIndex.end() && !state.gpuFailed && Placeholder(resource->GetDesc())) {
				const auto index = registered->second;
				auto& surface = state.surfaces[index];
				if (!surface.output)
					surface.output = AllocateOutput(state, index);
				if (surface.output) {
					lease = new OutputLease(surface.output, registered->first, index);
					const auto hr = resource->SetPrivateDataInterface(kOutputLeaseGuid, lease);
					if (FAILED(hr)) {
						lease->Release();
						lease = nullptr;
					}
					RefreshWork(state);
				}
			}
			if (lease) {
				auto replacement = *desc;
				replacement.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
				replacement.Texture2D.MipLevels = 1;
				auto& surface = state.surfaces[lease->surface];
				original(device, lease->output->texture, &replacement, handle);
				REX::INFO("WorldTexture: '{}' asset '{}' bound to output {} (engine owners {})",
					surface.view.id, surface.view.texture, lease->output->generation, lease->output->engineOwners.load());
				lease->Release();
				return;
			}
			original(device, resource, desc, handle);
		}

		D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* a_resource, D3D12_RESOURCE_STATES a_before,
			D3D12_RESOURCE_STATES a_after)
		{
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Transition.pResource = a_resource;
			barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			barrier.Transition.StateBefore = a_before;
			barrier.Transition.StateAfter = a_after;
			return barrier;
		}

		void GpuFailure(State& a_state, const char* a_operation, HRESULT a_hr)
		{
			if (!a_state.gpuFailed) {
				REX::ERROR("WorldTexture: {} failed (0x{:08X}); GPU copies disabled, resources retained", a_operation, static_cast<std::uint32_t>(a_hr));
			}
			a_state.gpuFailed = true;
			a_state.feedActive = false;
			a_state.feedPollPending = false;
			a_state.maintenancePending = false;
		}

		// Run only with queueMutex and mutex held. After the final engine owner
		// disappears, order a fence after prior DIRECT submissions as well as
		// our copies.
		bool QueueRetirements(State& state)
		{
			if (state.gpuFailed)
				return false;
			for (auto& surface : state.surfaces) {
				auto& output = surface.output;
				if (!output || output->engineOwners.load() || output->retirementFence)
					continue;
				const auto completion = state.nextCompletion++;
				const auto hr = state.engine.directQueue->Signal(state.completionFence, completion);
				if (FAILED(hr)) {
					GpuFailure(state, "engine retirement signal", hr);
					return false;
				}
				output->retirementFence = completion;
				REX::INFO("WorldTexture: '{}' output {} queued retirement fence {} after final engine owner", surface.view.id, output->generation, completion);
			}
			return true;
		}

		bool SafeToRetire(const std::shared_ptr<Output>& output, std::uint64_t completed)
		{
			return output && output->engineOwners.load() == 0 && output.use_count() == 1 &&
			       output->retirementFence != 0 && output->retirementFence <= completed;
		}

		bool RetireCopies(State& a_state)
		{
			if (!a_state.completionFence || a_state.gpuFailed)
				return false;
			const auto completed = a_state.completionFence->GetCompletedValue();
			if (completed == kFenceFailure) {
				const auto reason = a_state.engine.device->GetDeviceRemovedReason();
				GpuFailure(a_state, "local copy completion fence", FAILED(reason) ? reason : E_FAIL);
				return false;
			}
			std::erase_if(a_state.initializations, [&](const auto& init) { return init->completion <= completed; });
			for (auto& surface : a_state.surfaces) {
				if (surface.evictRequested && SafeToRetire(surface.output, completed) && (!surface.feed || a_state.service->IsIdle(surface.feed))) {
					REX::INFO("WorldTexture: '{}' evicted output {} after engine and GPU retirement", surface.view.id, surface.output->generation);
					surface.output.reset();
					surface.evictRequested = false;
				}
			}
			return true;
		}

		// queueMutex serializes the copy and engine ExecuteCommandLists calls.
		// Stable textures are shader-readable before and after every submission;
		// the engine never sees our temporary COPY_DEST state.

        void CopyPending(State& state)
        {
            std::scoped_lock lock(state.mutex);
            // Clear before QueueRetirements reads the owner counts, so a concurrent final release is never lost.
            const bool released = g_ownerReleased.exchange(false);
            const bool pollMaintenance = state.maintenancePollPending.exchange(false);
            if (!state.installed || state.gpuFailed || !state.service) return;
            if (released || (pollMaintenance && state.maintenancePending.load())) {
                if (!QueueRetirements(state) || !RetireCopies(state)) return;
                RefreshWork(state);
            }
            if (state.feedPollPending.exchange(false)) {
                bool feedStateChanged = false;
                for (auto& surface : state.surfaces) {
                    // An unloaded cell's material has no engine owner: nothing samples the output.
                    if (!surface.feed || !surface.demanded || surface.feedFailed || !surface.output || !surface.output->engineOwners.load()) continue;
                    const auto copyStatus = state.service->CopyFrame(surface.feed,surface.output->texture,surface.output->generation,state.engine.directQueue);
                    if (copyStatus.failed) {
                        const auto reason = state.engine.device->GetDeviceRemovedReason();
                        if (FAILED(reason)) {
                            GpuFailure(state, "surface frame copy", reason);
                            return;
                        }
                        surface.feedFailed = true;
                        feedStateChanged = true;
                    }
                }
                if (feedStateChanged) RefreshWork(state);
            }
        }
        thread_local bool insideSubmit{};

		void STDMETHODCALLTYPE ExecuteThunk(ID3D12CommandQueue* a_queue, UINT a_count, ID3D12CommandList* const* a_lists)
		{
			const auto original = g_execute.load(std::memory_order_acquire);
			if (!original)
				return;
			auto& state = GetState();
			// The engine submits many lists per frame; most need nothing from us.
			if (insideSubmit || a_queue != state.engine.directQueue ||
				!(state.feedPollPending.load() || state.maintenancePollPending.load() || g_ownerReleased.load())) {
				original(a_queue, a_count, a_lists);
				return;
			}
			std::scoped_lock queueLock(state.queueMutex);
            struct Guard { Guard(){insideSubmit=true;} ~Guard(){insideSubmit=false;} } guard;
			if (state.feedPollPending.load() || state.maintenancePollPending.load() || g_ownerReleased.load())
				CopyPending(state);
			original(a_queue, a_count, a_lists);
		}

		void ReleaseUninstalled(State& a_state)
		{
			for (auto& surface : a_state.surfaces) surface.output.reset();
			SafeRelease(a_state.completionFence);
			SafeRelease(a_state.engine.directQueue);
			SafeRelease(a_state.engine.device);
		}

		std::shared_ptr<Output> AllocateOutput(State& state, std::size_t index)
		{
			auto& surface = state.surfaces[index];
			auto* device = state.engine.device;
			if (!QueueRetirements(state) || !RetireCopies(state))
				return {};
			D3D12_RESOURCE_DESC desc{};
			desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
			desc.Width = surface.view.width;
			desc.Height = surface.view.height;
			desc.DepthOrArraySize = 1;
			desc.MipLevels = 1;
			desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
			desc.SampleDesc.Count = 1;
			const auto allocation = device->GetResourceAllocationInfo(0, 1, &desc);
			if (allocation.SizeInBytes == kFenceFailure || state.memory.resident.load() + allocation.SizeInBytes > kOutputCapBytes) {
				REX::WARN("WorldTexture: '{}' output of {} bytes would exceed the cap ({} / {} bytes resident); material remains its placeholder until asset reload",
					surface.view.id, allocation.SizeInBytes, state.memory.resident.load(), kOutputCapBytes);
				return {};
			}
			auto                  output = std::make_shared<Output>();
			auto                  init = std::make_unique<Initialization>();
			D3D12_HEAP_PROPERTIES heap{};
			heap.Type = D3D12_HEAP_TYPE_DEFAULT;
			heap.CreationNodeMask = 1;
			heap.VisibleNodeMask = 1;
			if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
					nullptr, IID_PPV_ARGS(&output->texture))))
				return {};
			output->bytes = allocation.SizeInBytes;
			output->generation = state.nextOutput++;
			output->accounting = &state.memory;
			state.memory.resident.fetch_add(output->bytes);
			D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
			UINT64                             uploadBytes = 0;
			device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &uploadBytes);
			D3D12_RESOURCE_DESC uploadDesc{};
			uploadDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			uploadDesc.Width = uploadBytes;
			uploadDesc.Height = 1;
			uploadDesc.DepthOrArraySize = 1;
			uploadDesc.MipLevels = 1;
			uploadDesc.SampleDesc.Count = 1;
			uploadDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			heap.Type = D3D12_HEAP_TYPE_UPLOAD;
			if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &uploadDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
					nullptr, IID_PPV_ARGS(&init->upload))) ||
				FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&init->allocator))) ||
				FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, init->allocator, nullptr, IID_PPV_ARGS(&init->list))))
				return {};
			void*             mapped = nullptr;
			const D3D12_RANGE noRead{ 0, 0 };
			if (FAILED(init->upload->Map(0, &noRead, &mapped)))
				return {};
			// CopyTextureRegion reads the valid texels in each row; row-pitch padding is unused.
			for (std::uint32_t row = 0; row < surface.view.height; ++row) {
				auto* pixels = reinterpret_cast<std::uint32_t*>(static_cast<std::byte*>(mapped) + footprint.Offset + row * footprint.Footprint.RowPitch);
				std::fill_n(pixels, surface.view.width, 0xff000000u);
			}
			init->upload->Unmap(0, nullptr);
			D3D12_TEXTURE_COPY_LOCATION source{};
			source.pResource = init->upload;
			source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
			source.PlacedFootprint = footprint;
			D3D12_TEXTURE_COPY_LOCATION destination{};
			destination.pResource = output->texture;
			destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			init->list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
			const auto barrier = Transition(output->texture, D3D12_RESOURCE_STATE_COPY_DEST, kShaderState);
			init->list->ResourceBarrier(1, &barrier);
			if (FAILED(init->list->Close()))
				return {};
			init->output = output;
			auto* pending = init.get();
			state.initializations.push_back(std::move(init));  // Pin before submission, including signal failure.
			ID3D12CommandList* lists[]{ pending->list };
			g_execute.load(std::memory_order_acquire)(state.engine.directQueue, 1, lists);
			const auto completion = state.nextCompletion++;
			const auto hr = state.engine.directQueue->Signal(state.completionFence, completion);
			if (FAILED(hr)) {
				GpuFailure(state, "output initialization signal", hr);
				return {};
			}
			pending->completion = completion;
			REX::INFO("WorldTexture: '{}' allocated output {} ({} bytes; {} / {} resident)",
				surface.view.id, output->generation, output->bytes, state.memory.resident.load(), kOutputCapBytes);
			return output;
		}

	}

	bool Configure(std::span<const SurfaceDesc> descriptions)
	{
		auto&            state = GetState();
		std::scoped_lock lock(state.mutex);
		if (state.hooksAttempted)
			return false;
		state.surfaces.resize(descriptions.size());
		state.count = descriptions.size();
		state.assetIndex.clear();
		for (std::size_t i = 0; i < state.count; ++i) {
			state.surfaces[i].view = descriptions[i];
			state.assetIndex.emplace(WorldAssets::KeyForPath(descriptions[i].texture), i);
		}
		state.enabled.store(state.count != 0, std::memory_order_release);
		return true;
	}

	bool Install()
	{
		auto& state = GetState();
		if (state.installed.load(std::memory_order_acquire))
			return true;
		if (!state.enabled.load(std::memory_order_acquire))
			return false;
		std::scoped_lock queueLock(state.queueMutex);
		std::scoped_lock lock(state.mutex);
		if (state.installed)
			return true;
		if (state.hooksAttempted || state.count == 0)
			return false;
		if (!EngineTextureIdentity::Install()) {
			state.hooksAttempted = true;
			return false;
		}
		state.engine = LocateEngineD3D12();
		if (!state.engine)
			return false;
		if (FAILED(state.engine.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state.completionFence)))) {
			REX::ERROR("WorldTexture: completion fence creation failed");
			ReleaseUninstalled(state);
			state.hooksAttempted = true;
			return false;
		}
		// Publish the originals before patching: render threads can enter either
		// hook immediately. Output initialization is queued before each asset binding.
		state.hooksAttempted = true;

		auto** queueSlot = &(*reinterpret_cast<void***>(state.engine.directQueue))[kExecuteSlot];
		g_execute.store(reinterpret_cast<ExecuteFn>(*queueSlot), std::memory_order_release);
		if (!REL::WriteSafeData(queueSlot, reinterpret_cast<void*>(&ExecuteThunk)) && *queueSlot != reinterpret_cast<void*>(&ExecuteThunk)) {
			REX::ERROR("WorldTexture: ExecuteCommandLists hook installation failed");
			ReleaseUninstalled(state);
			return false;
		}
		auto** deviceSlot = &(*reinterpret_cast<void***>(state.engine.device))[kCreateSrvSlot];
		g_createSrv.store(reinterpret_cast<CreateSrvFn>(*deviceSlot), std::memory_order_release);
		if (!REL::WriteSafeData(deviceSlot, reinterpret_cast<void*>(&CreateSrvThunk)) && *deviceSlot != reinterpret_cast<void*>(&CreateSrvThunk)) {
			REX::ERROR("WorldTexture: CreateShaderResourceView hook installation failed");
			return false;
		}
		state.installed = true;
		REX::INFO("WorldTexture: installed for {} surfaces (named material textures; frame copies by OSF UI core)", state.count);
		return true;
	}

	bool IsInstalled()
	{
		return GetState().installed.load(std::memory_order_acquire);
	}


    void SetService(API::Surfaces::IService* service) { GetState().service=service; }
    void SetDemand(std::span<const std::uint32_t> bindingCounts)
    {
        auto& state=GetState();
        std::scoped_lock lock(state.mutex);
        if (!state.service || bindingCounts.size()!=state.count) return;
        // Bindings outlive cell unloads; only a material the engine still holds is worth feeding.
        const auto now=std::chrono::steady_clock::now();
        for (std::size_t index=0;index<state.count;++index) {
            auto& surface=state.surfaces[index];
            const bool bound=bindingCounts[index]!=0;
            surface.demanded=bound && surface.output && surface.output->engineOwners.load();
            if (surface.demanded) surface.residentAt=now;
            surface.evictRequested=!surface.demanded;
            if (surface.feed && surface.feedFailed) {
                if (state.service->IsIdle(surface.feed)) {
                    state.service->Release(surface.feed);
                    surface.feed = 0;
                    surface.feedFailed = false;
                }
            } else if (surface.demanded) {
                if (!surface.feed) surface.feed=state.service->Acquire(surface.view.id.c_str());
            } else if (surface.feed && (!bound || now-surface.residentAt >= kFeedGrace) && state.service->IsIdle(surface.feed)) {
                state.service->Release(surface.feed); surface.feed=0;
            }
        }
        RefreshWork(state);
        // Browser frames are complete snapshots. One poll on the next DIRECT submission
        // consumes the newest available frame; maintenance polls at most once per tick while
        // owner loss still wakes retirement immediately.
        if (state.feedActive.load()) state.feedPollPending = true;
        if (state.maintenancePending.load()) state.maintenancePollPending = true;
    }
    API::Surfaces::Handle Feed(std::size_t index)
    {
        auto& state=GetState(); std::scoped_lock lock(state.mutex);
        return index<state.count ? state.surfaces[index].feed : 0;
    }
}
