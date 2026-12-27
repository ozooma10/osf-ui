#include "Skyrim/Composite/D3D11OverlayRenderer.h"
#include "Skyrim/Composite/DxvkVulkanImporter.h"

#include "Core/Log.h"
#include "Render/SharedFrameConsumer.h"
#include "Win32Util.h"

#include "OverlayVS.h"
#include "OverlayPS.h"

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOGDI
#	define NOGDI
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include "Skyrim/Composite/D3D11Submission.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>

namespace OSFUI::Skyrim
{
	namespace
	{
		using osfui::win32::SafeRelease;

		constexpr std::uintptr_t kImmediateListId = 1;
		constexpr std::uintptr_t kImmediateQueueId = 1;

		// Both CS HDR and the DX12 frame-generation proxy consume a full-size
		// premultiplied SDR UI layer. Never blend browser pixels into an HDR scene
		// texture, a stale pre-resize view, or another device's target.
		bool IsCommunityShadersUI(ID3D11RenderTargetView& view, ID3D11DeviceContext& context,
			std::uint32_t width, std::uint32_t height) noexcept
		{
			using Microsoft::WRL::ComPtr;
			D3D11_RENDER_TARGET_VIEW_DESC desc{};
			view.GetDesc(&desc);
			if (desc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || desc.Texture2D.MipSlice != 0 ||
				desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return false;

			// Streamline can wrap the engine device pointer. Compare the devices
			// reported by the immediate context and view instead.
			ComPtr<ID3D11Device> contextDevice;
			ComPtr<ID3D11Device> viewDevice;
			context.GetDevice(&contextDevice);
			view.GetDevice(&viewDevice);
			if (!viewDevice || viewDevice.Get() != contextDevice.Get()) return false;

			ComPtr<ID3D11Resource> resource;
			ComPtr<ID3D11Texture2D> texture;
			view.GetResource(&resource);
			if (!resource || FAILED(resource.As(&texture))) return false;
			D3D11_TEXTURE2D_DESC target{};
			texture->GetDesc(&target);
			return target.Width == width && target.Height == height;
		}

		// Preserves every D3D11 immediate-context binding touched by the overlay draw
		// so Skyrim, ENB, Community Shaders, and ImGui see untouched pipeline state.
		struct D3D11StateGuard
		{
			ID3D11DeviceContext* ctx{ nullptr };
			ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
			ID3D11DepthStencilView* dsv{ nullptr };
			ID3D11UnorderedAccessView* uavs[D3D11_1_UAV_SLOT_COUNT]{};
			UINT uavEnd{};
			ID3D11Predicate* predicate{ nullptr };
			BOOL predicateValue{};
			D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
			UINT numViewports{ D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE };
			D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
			UINT numScissors{ D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE };
			ID3D11BlendState* blend{ nullptr };
			FLOAT blendFactor[4]{};
			UINT sampleMask{ 0xFFFFFFFFu };
			ID3D11DepthStencilState* depthStencil{ nullptr };
			UINT stencilRef{ 0 };
			ID3D11RasterizerState* rasterizer{ nullptr };
			ID3D11InputLayout* inputLayout{ nullptr };
			D3D11_PRIMITIVE_TOPOLOGY topology{ D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED };
			ID3D11VertexShader* vs{ nullptr };
			ID3D11ClassInstance* vsInstances[256]{};
			UINT vsInstanceCount{ 256 };
			ID3D11PixelShader* ps{ nullptr };
			ID3D11ClassInstance* psInstances[256]{};
			UINT psInstanceCount{ 256 };
			ID3D11GeometryShader* gs{ nullptr };
			ID3D11ClassInstance* gsInstances[256]{};
			UINT gsInstanceCount{ 256 };
			ID3D11HullShader* hs{ nullptr };
			ID3D11ClassInstance* hsInstances[256]{};
			UINT hsInstanceCount{ 256 };
			ID3D11DomainShader* ds{ nullptr };
			ID3D11ClassInstance* dsInstances[256]{};
			UINT dsInstanceCount{ 256 };
			ID3D11ShaderResourceView* psSrv0{ nullptr };
			ID3D11SamplerState* psSampler0{ nullptr };

			D3D11StateGuard(ID3D11DeviceContext* a_ctx, UINT a_uavCount) : ctx(a_ctx), uavEnd(a_uavCount)
			{
				ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
				if (uavEnd) {
					ctx->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, uavEnd, uavs);
					while (uavEnd && !uavs[uavEnd - 1]) --uavEnd;
				}
				ctx->GetPredication(&predicate, &predicateValue);
				if (predicate) ctx->SetPredication(nullptr, FALSE);
				ctx->RSGetViewports(&numViewports, viewports);
				ctx->RSGetScissorRects(&numScissors, scissors);
				ctx->OMGetBlendState(&blend, blendFactor, &sampleMask);
				ctx->OMGetDepthStencilState(&depthStencil, &stencilRef);
				ctx->RSGetState(&rasterizer);
				ctx->IAGetInputLayout(&inputLayout);
				ctx->IAGetPrimitiveTopology(&topology);
				ctx->VSGetShader(&vs, vsInstances, &vsInstanceCount);
				ctx->PSGetShader(&ps, psInstances, &psInstanceCount);
				ctx->GSGetShader(&gs, gsInstances, &gsInstanceCount);
				ctx->HSGetShader(&hs, hsInstances, &hsInstanceCount);
				ctx->DSGetShader(&ds, dsInstances, &dsInstanceCount);
				ctx->PSGetShaderResources(0, 1, &psSrv0);
				ctx->PSGetSamplers(0, 1, &psSampler0);
			}

			~D3D11StateGuard()
			{
				if (!ctx) return;
				if (uavEnd) {
					// RTVs and pixel UAVs share slots. Preserve hidden UAV counters.
					UINT rtCount = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
					while (rtCount && !rtvs[rtCount - 1]) --rtCount;
					ctx->OMSetRenderTargetsAndUnorderedAccessViews(
						rtCount, rtvs, dsv, rtCount, uavEnd - rtCount, uavs + rtCount, nullptr);
				} else {
					ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
				}
				ctx->RSSetViewports(numViewports, viewports);
				ctx->RSSetScissorRects(numScissors, scissors);
				ctx->OMSetBlendState(blend, blendFactor, sampleMask);
				ctx->OMSetDepthStencilState(depthStencil, stencilRef);
				ctx->RSSetState(rasterizer);
				ctx->IASetInputLayout(inputLayout);
				ctx->IASetPrimitiveTopology(topology);
				ctx->VSSetShader(vs, vsInstances, vsInstanceCount);
				ctx->PSSetShader(ps, psInstances, psInstanceCount);
				ctx->GSSetShader(gs, gsInstances, gsInstanceCount);
				ctx->HSSetShader(hs, hsInstances, hsInstanceCount);
				ctx->DSSetShader(ds, dsInstances, dsInstanceCount);
				ctx->PSSetShaderResources(0, 1, &psSrv0);
				ctx->PSSetSamplers(0, 1, &psSampler0);

				if (predicate) ctx->SetPredication(predicate, predicateValue);
				SafeRelease(predicate);
				for (UINT i = 0; i < uavEnd; ++i) SafeRelease(uavs[i]);
				for (auto*& rtv : rtvs) SafeRelease(rtv);
				SafeRelease(dsv);
				SafeRelease(blend);
				SafeRelease(depthStencil);
				SafeRelease(rasterizer);
				SafeRelease(inputLayout);
				SafeRelease(vs);
				for (UINT i = 0; i < vsInstanceCount; ++i) SafeRelease(vsInstances[i]);
				SafeRelease(ps);
				for (UINT i = 0; i < psInstanceCount; ++i) SafeRelease(psInstances[i]);
				SafeRelease(gs);
				for (UINT i = 0; i < gsInstanceCount; ++i) SafeRelease(gsInstances[i]);
				SafeRelease(hs);
				for (UINT i = 0; i < hsInstanceCount; ++i) SafeRelease(hsInstances[i]);
				SafeRelease(ds);
				for (UINT i = 0; i < dsInstanceCount; ++i) SafeRelease(dsInstances[i]);
				SafeRelease(psSrv0);
				SafeRelease(psSampler0);
			}
		};

	}

	struct D3D11OverlayRenderer::Impl
	{
		std::shared_ptr<SharedFrameConsumer> frames;
		FallbackCallback onFallback;
		const char* pendingFallback{};

		ID3D11Device* device{ nullptr };
		ID3D11Device1* device1{ nullptr };
		ID3D11Device5* device5{ nullptr };
		ID3D11DeviceContext* context{ nullptr };
		UINT omUavCount{};
		ID3D11DeviceContext4* context4{ nullptr };

		ID3D11VertexShader* vs{ nullptr };
		ID3D11PixelShader* ps{ nullptr };
		ID3D11SamplerState* sampler{ nullptr };
		ID3D11BlendState* blend{ nullptr };
		ID3D11RasterizerState* rasterizer{ nullptr };
		ID3D11DepthStencilState* depthStencil{ nullptr };

		ReadRetirement retirement;
		std::uint64_t nextSubmitValue{ 0 };
		std::uint64_t lastCompletedValue{ 0 };

		mutable std::mutex drawMutex;
		ActiveTransport transport{ ActiveTransport::NativeD3D11 };
		ActiveTransport ringTransport{ ActiveTransport::NativeD3D11 };

		// Native D3D11 shared ring slots
		std::array<ID3D11Texture2D*, SharedRingDesc::kMaxSlots> sharedTextures{};
		std::array<ID3D11ShaderResourceView*, SharedRingDesc::kMaxSlots> sharedSrvs{};
		ID3D11Fence* produceFence{ nullptr };

		// DXVK Vulkan zero-copy importer
		DxvkVulkanImporter dxvkImporter;

		// SharedMemory upload fallback
		const std::byte* sharedMemoryView{ nullptr };
		ID3D11Texture2D* shmTexture{ nullptr };
		ID3D11ShaderResourceView* shmSrv{ nullptr };
		std::uint64_t shmUploadedSerial{ 0 };
		std::uint32_t rowPitch{ 0 };
		std::uint64_t slotBytes{ 0 };

		std::uint32_t slotCount{ 0 };
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };
		std::uint64_t activeGeneration{ 0 };

		std::atomic_bool visible{ false };
		bool initialized{ false };
		bool firstDrawLogged{ false };

		[[nodiscard]] bool RingReadyLocked() const noexcept
		{
			if (slotCount == 0) return false;
			switch (ringTransport) {
				case ActiveTransport::NativeD3D11:
					return sharedSrvs[0] != nullptr && produceFence != nullptr;
				case ActiveTransport::DxvkVulkanInterop:
					return dxvkImporter.IsReady();
				case ActiveTransport::SharedMemory:
					return sharedMemoryView != nullptr && shmSrv != nullptr;
			}
			return false;
		}

		[[nodiscard]] std::uint64_t ProducedSerialLocked() const noexcept
		{
			switch (ringTransport) {
				case ActiveTransport::NativeD3D11:
					return produceFence ? produceFence->GetCompletedValue() : 0;
				case ActiveTransport::DxvkVulkanInterop:
					return dxvkImporter.ProducedSerial();
				case ActiveTransport::SharedMemory:
					return SharedRingDesc::kSharedMemoryProduced;
			}
			return 0;
		}

		// A hidden view may be waiting on its first reveal and never reach Composite.
		[[nodiscard]] std::optional<std::uint64_t> PollProducedSerialLocked()
		{
			const auto produced = ProducedSerialLocked();
			if (produced != UINT64_MAX) return produced;
			RequestFallbackLocked("GPU produce fence failed");
			return std::nullopt;
		}

		void ReleaseRingLocked()
		{
			for (std::size_t i = 0; i < SharedRingDesc::kMaxSlots; ++i) {
				SafeRelease(sharedSrvs[i]);
				SafeRelease(sharedTextures[i]);
			}
			SafeRelease(produceFence);
			dxvkImporter.Release();
			if (sharedMemoryView) {
				::UnmapViewOfFile(sharedMemoryView);
				sharedMemoryView = nullptr;
			}
			SafeRelease(shmSrv);
			SafeRelease(shmTexture);
			shmUploadedSerial = 0;
			rowPitch = 0;
			slotBytes = 0;
			slotCount = 0;
			width = 0;
			height = 0;
			activeGeneration = 0;
		}

		void DrainRetirementsLocked()
		{
			const auto completed = retirement.Poll(device, context);
			if (completed > lastCompletedValue) {
				lastCompletedValue = completed;
				frames->Completed(kImmediateQueueId, completed);
			}
		}

		bool AdoptSharedMemoryLocked(const SharedRingDesc& a_pending)
		{
			if (!a_pending.HasValidSharedMemoryLayout()) return false;
			const auto totalBytes = static_cast<SIZE_T>(a_pending.slotBytes * a_pending.slotCount);
			void* mapped = ::MapViewOfFile(a_pending.sharedMemory, FILE_MAP_READ, 0, 0, totalBytes);
			if (!mapped) {
				REX::ERROR("D3D11OverlayRenderer: MapViewOfFile failed ({})", ::GetLastError());
				return false;
			}

			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = a_pending.width;
			desc.Height = a_pending.height;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

			if (FAILED(device->CreateTexture2D(&desc, nullptr, &shmTexture)) || !shmTexture) {
				::UnmapViewOfFile(mapped);
				return false;
			}
			if (FAILED(device->CreateShaderResourceView(shmTexture, nullptr, &shmSrv)) || !shmSrv) {
				SafeRelease(shmTexture);
				::UnmapViewOfFile(mapped);
				return false;
			}

			sharedMemoryView = static_cast<const std::byte*>(mapped);
			rowPitch = a_pending.rowPitch;
			slotBytes = a_pending.slotBytes;
			slotCount = a_pending.slotCount;
			width = a_pending.width;
			height = a_pending.height;
			activeGeneration = a_pending.generation;
			ringTransport = ActiveTransport::SharedMemory;
			shmUploadedSerial = 0;
			REX::INFO("D3D11OverlayRenderer: adopted shared-memory ring {}x{} ({} slots, gen {})",
				width, height, slotCount, activeGeneration);
			return true;
		}

		bool AdoptNativeD3D11Locked(const SharedRingDesc& a_pending)
		{
			if (!device1 || !device5 || !context4 || !a_pending.produceFence ||
				a_pending.slotCount == 0 || a_pending.slotCount > SharedRingDesc::kMaxSlots) {
				return false;
			}
			for (std::uint32_t i = 0; i < a_pending.slotCount; ++i) {
				if (!a_pending.slotHandles[i]) return false;
				if (const HRESULT hr = device1->OpenSharedResource1(
						a_pending.slotHandles[i], __uuidof(ID3D11Texture2D),
						reinterpret_cast<void**>(&sharedTextures[i]));
					FAILED(hr) || !sharedTextures[i]) {
					REX::WARN("D3D11OverlayRenderer: OpenSharedResource1(slot {}) failed (hr=0x{:08X})",
						i, static_cast<std::uint32_t>(hr));
					return false;
				}
				if (const HRESULT hr = device->CreateShaderResourceView(sharedTextures[i], nullptr, &sharedSrvs[i]);
					FAILED(hr) || !sharedSrvs[i]) {
					REX::WARN("D3D11OverlayRenderer: CreateShaderResourceView(slot {}) failed (hr=0x{:08X})",
						i, static_cast<std::uint32_t>(hr));
					return false;
				}
			}
			if (const HRESULT hr = device5->OpenSharedFence(
					a_pending.produceFence, __uuidof(ID3D11Fence),
					reinterpret_cast<void**>(&produceFence));
				FAILED(hr) || !produceFence) {
				REX::WARN("D3D11OverlayRenderer: OpenSharedFence failed (hr=0x{:08X})",
					static_cast<std::uint32_t>(hr));
				return false;
			}

			slotCount = a_pending.slotCount;
			width = a_pending.width;
			height = a_pending.height;
			activeGeneration = a_pending.generation;
			ringTransport = ActiveTransport::NativeD3D11;
			REX::INFO("D3D11OverlayRenderer: adopted zero-copy D3D11 ring {}x{} ({} slots, gen {})",
				width, height, slotCount, activeGeneration);
			return true;
		}

		bool AdoptDxvkVulkanLocked(const SharedRingDesc& a_pending)
		{
			if (!dxvkImporter.AdoptRing(device, a_pending)) {
				return false;
			}
			slotCount = a_pending.slotCount;
			width = a_pending.width;
			height = a_pending.height;
			activeGeneration = a_pending.generation;
			ringTransport = ActiveTransport::DxvkVulkanInterop;
			return true;
		}

		void RequestFallbackLocked(const char* a_reason)
		{
			if (transport != ActiveTransport::SharedMemory) pendingFallback = a_reason;
			transport = ActiveTransport::SharedMemory;
			slotCount = 0;  // Stop recording reads. Retain resources until existing reads retire.
			frames->RequestSharedMemory();
		}

		void TryAdoptPendingRingLocked()
		{
			if (!initialized || !frames || !frames->HasPendingRing()) return;
			auto pending = frames->TakeRingIfIdle();
			if (!pending) return;

			ReleaseRingLocked();

			bool ok = false;
			if (pending->IsSharedMemory()) {
				ok = AdoptSharedMemoryLocked(*pending);
			} else if (transport == ActiveTransport::DxvkVulkanInterop) {
				ok = AdoptDxvkVulkanLocked(*pending);
			} else if (transport == ActiveTransport::NativeD3D11) {
				ok = AdoptNativeD3D11Locked(*pending);
			}
			if (!ok) {
				ReleaseRingLocked();
				if (pending->IsSharedMemory()) {
					frames->ReportRingFailure(pending->generation);
				} else {
					RequestFallbackLocked(transport == ActiveTransport::DxvkVulkanInterop ?
						"DXVK Vulkan external-memory ring adoption failed" :
						"D3D11 OpenSharedResource1/OpenSharedFence failed");
				}
			}
			SharedFrameConsumer::CloseHandles(*pending);
		}

		bool UploadSharedMemoryLocked(std::uint32_t a_slot, std::uint64_t a_serial)
		{
			if (shmUploadedSerial == a_serial) return true;
			if (!sharedMemoryView || !shmTexture || a_slot >= slotCount) return false;

			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(context->Map(shmTexture, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) {
				return false;
			}
			const auto* src = sharedMemoryView + static_cast<std::size_t>(a_slot) * static_cast<std::size_t>(slotBytes);
			auto* dst = static_cast<std::byte*>(mapped.pData);
			const auto copyRowBytes = static_cast<std::size_t>(width) * 4u;
			if (mapped.RowPitch == rowPitch) {
				const auto totalBytes = static_cast<std::size_t>(height - 1u) * rowPitch + copyRowBytes;
				std::memcpy(dst, src, totalBytes);
			} else {
				for (std::uint32_t y = 0; y < height; ++y) {
					std::memcpy(dst + static_cast<std::size_t>(y) * mapped.RowPitch,
						src + static_cast<std::size_t>(y) * rowPitch, copyRowBytes);
				}
			}
			context->Unmap(shmTexture, 0);
			shmUploadedSerial = a_serial;
			return true;
		}

		void TrackSubmissionLocked()
		{
			const std::uintptr_t listId = kImmediateListId;
			const std::uint64_t submitVal = ++nextSubmitValue;
			frames->Submitted({ &listId, 1 }, kImmediateQueueId, submitVal);
			retirement.Submit(device, context, submitVal, [this](auto* fence, auto value) {
				return context4->Signal(fence, value);
			});
		}
	};

	D3D11OverlayRenderer::D3D11OverlayRenderer(std::shared_ptr<SharedFrameConsumer> a_frames, FallbackCallback a_onFallback)
		: m_impl(std::make_unique<Impl>())
	{
		m_impl->frames = std::move(a_frames);
		m_impl->onFallback = std::move(a_onFallback);
	}

	D3D11OverlayRenderer::~D3D11OverlayRenderer()
	{
		Shutdown();
	}

	bool D3D11OverlayRenderer::Initialize(ID3D11Device* a_device, ID3D11DeviceContext* a_context, ActiveTransport a_transport)
	{
		Shutdown();
		if (!a_device || !a_context) return false;

		auto& impl = *m_impl;
		std::scoped_lock lock(impl.drawMutex);

		impl.device = a_device;
		impl.device->AddRef();
		const auto level = a_device->GetFeatureLevel();
		impl.omUavCount = level >= D3D_FEATURE_LEVEL_11_1 ? D3D11_1_UAV_SLOT_COUNT :
			level >= D3D_FEATURE_LEVEL_11_0 ? D3D11_PS_CS_UAV_REGISTER_COUNT : 0;
		impl.context = a_context;
		impl.context->AddRef();
		impl.transport = a_transport;

		(void)impl.device->QueryInterface(__uuidof(ID3D11Device1), reinterpret_cast<void**>(&impl.device1));
		(void)impl.device->QueryInterface(__uuidof(ID3D11Device5), reinterpret_cast<void**>(&impl.device5));
		(void)impl.context->QueryInterface(__uuidof(ID3D11DeviceContext4), reinterpret_cast<void**>(&impl.context4));

		impl.retirement.Initialize(impl.device5, impl.context4);

		if (FAILED(impl.device->CreateVertexShader(OverlayVS, sizeof(OverlayVS), nullptr, &impl.vs)) || !impl.vs) {
			REX::ERROR("D3D11OverlayRenderer: CreateVertexShader failed");
			return false;
		}
		if (FAILED(impl.device->CreatePixelShader(OverlayPS, sizeof(OverlayPS), nullptr, &impl.ps)) || !impl.ps) {
			REX::ERROR("D3D11OverlayRenderer: CreatePixelShader failed");
			return false;
		}

		D3D11_SAMPLER_DESC samp{};
		samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samp.MaxLOD = D3D11_FLOAT32_MAX;
		if (FAILED(impl.device->CreateSamplerState(&samp, &impl.sampler)) || !impl.sampler) {
			REX::ERROR("D3D11OverlayRenderer: CreateSamplerState failed");
			return false;
		}

		D3D11_BLEND_DESC blend{};
		auto& rt = blend.RenderTarget[0];
		rt.BlendEnable = TRUE;
		rt.SrcBlend = D3D11_BLEND_ONE;
		rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		rt.BlendOp = D3D11_BLEND_OP_ADD;
		rt.SrcBlendAlpha = D3D11_BLEND_ONE;
		rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
		rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		if (FAILED(impl.device->CreateBlendState(&blend, &impl.blend)) || !impl.blend) {
			REX::ERROR("D3D11OverlayRenderer: CreateBlendState failed");
			return false;
		}

		D3D11_RASTERIZER_DESC rast{};
		rast.FillMode = D3D11_FILL_SOLID;
		rast.CullMode = D3D11_CULL_NONE;
		rast.DepthClipEnable = FALSE;
		rast.ScissorEnable = FALSE;
		if (FAILED(impl.device->CreateRasterizerState(&rast, &impl.rasterizer)) || !impl.rasterizer) {
			REX::ERROR("D3D11OverlayRenderer: CreateRasterizerState failed");
			return false;
		}

		D3D11_DEPTH_STENCIL_DESC ds{};
		ds.DepthEnable = FALSE;
		ds.StencilEnable = FALSE;
		if (FAILED(impl.device->CreateDepthStencilState(&ds, &impl.depthStencil)) || !impl.depthStencil) {
			REX::ERROR("D3D11OverlayRenderer: CreateDepthStencilState failed");
			return false;
		}

		impl.initialized = true;
		REX::INFO("D3D11OverlayRenderer: ready (transport={}, retire={})",
			ActiveTransportName(impl.transport), impl.retirement.UsesFence() ? "ID3D11Fence" : "ID3D11Query");
		return true;
	}

	void D3D11OverlayRenderer::Shutdown()
	{
		auto& impl = *m_impl;
		std::scoped_lock lock(impl.drawMutex);
		impl.initialized = false;
		impl.ReleaseRingLocked();
		impl.retirement = {};
		impl.pendingFallback = nullptr;
		SafeRelease(impl.depthStencil);
		SafeRelease(impl.rasterizer);
		SafeRelease(impl.blend);
		SafeRelease(impl.sampler);
		SafeRelease(impl.ps);
		SafeRelease(impl.vs);
		SafeRelease(impl.context4);
		SafeRelease(impl.device5);
		SafeRelease(impl.device1);
		SafeRelease(impl.context);
		SafeRelease(impl.device);
	}

	void D3D11OverlayRenderer::Update()
	{
		auto& impl = *m_impl;
		const char* reason{};
		{
			std::scoped_lock lock(impl.drawMutex);
			if (!impl.initialized) return;
			impl.DrainRetirementsLocked();
			impl.TryAdoptPendingRingLocked();
			if (impl.ringTransport != ActiveTransport::DxvkVulkanInterop) impl.dxvkImporter.Release();
			reason = std::exchange(impl.pendingFallback, nullptr);
		}
		if (reason && impl.onFallback) impl.onFallback(reason);
	}

	void D3D11OverlayRenderer::SetVisible(bool a_visible) noexcept
	{
		m_impl->visible.store(a_visible, std::memory_order_release);
		if (m_impl->frames) m_impl->frames->SetVisible(a_visible);
	}

	bool D3D11OverlayRenderer::IsVisible() const noexcept
	{
		return m_impl->visible.load(std::memory_order_acquire);
	}

	bool D3D11OverlayRenderer::RevealFrameReady(std::uint32_t a_width, std::uint32_t a_height) const
	{
		auto& impl = *m_impl;
		std::scoped_lock lock(impl.drawMutex);
		if (!impl.initialized || !impl.frames || !impl.RingReadyLocked()) return false;
		const auto produced = impl.PollProducedSerialLocked();
		return produced && impl.frames->RevealReady(impl.activeGeneration, *produced, a_width, a_height);
	}

	bool D3D11OverlayRenderer::PreparedFrameReady(std::uint32_t a_width, std::uint32_t a_height) const
	{
		auto& impl = *m_impl;
		std::scoped_lock lock(impl.drawMutex);
		if (!impl.initialized || !impl.frames || !impl.RingReadyLocked()) return false;
		const auto produced = impl.PollProducedSerialLocked();
		if (!produced) return false;
		return impl.frames->PreparationReady(impl.activeGeneration, *produced, a_width, a_height);
	}

	bool D3D11OverlayRenderer::Composite(ID3D11RenderTargetView* backBuffer, std::uint32_t width,
		std::uint32_t height, ID3D11RenderTargetView* communityShadersUI)
	{
		auto& impl = *m_impl;
		if (!backBuffer || !width || !height || !IsVisible()) return false;

		std::scoped_lock lock(impl.drawMutex);
		if (!impl.initialized || !impl.frames) return false;

		impl.DrainRetirementsLocked();
		impl.TryAdoptPendingRingLocked();
		if (!impl.RingReadyLocked()) return false;

		const auto produced = impl.PollProducedSerialLocked();
		if (!produced) return false;

		const auto frame = impl.frames->Record(kImmediateListId, impl.activeGeneration, *produced);
		if (!frame) return false;

		ID3D11ShaderResourceView* srv = nullptr;
		if (impl.ringTransport == ActiveTransport::NativeD3D11) {
			if (frame->sharedSlot >= impl.slotCount || !impl.sharedSrvs[frame->sharedSlot]) {
				impl.frames->DiscardRecorded(kImmediateListId);
				return false;
			}
			if (impl.context4 && impl.produceFence) {
				if (FAILED(impl.context4->Wait(impl.produceFence, frame->frameIndex))) {
					impl.RequestFallbackLocked("D3D11 produce fence wait failed");
					impl.frames->DiscardRecorded(kImmediateListId);
					return false;
				}
			}
			srv = impl.sharedSrvs[frame->sharedSlot];
		} else if (impl.ringTransport == ActiveTransport::DxvkVulkanInterop) {
			if (!impl.dxvkImporter.PrepareSlot(frame->sharedSlot, frame->frameIndex)) {
				impl.RequestFallbackLocked("DXVK Vulkan copy failed");
				impl.frames->DiscardRecorded(kImmediateListId);
				return false;
			}
			srv = impl.dxvkImporter.DestinationSrv();
		} else {
			if (!impl.UploadSharedMemoryLocked(frame->sharedSlot, frame->frameIndex)) {
				impl.frames->DiscardRecorded(kImmediateListId);
				return false;
			}
			srv = impl.shmSrv;
		}

		if (!srv) {
			impl.frames->DiscardRecorded(kImmediateListId);
			return false;
		}

		const bool useUI = communityShadersUI && communityShadersUI != backBuffer &&
			IsCommunityShadersUI(*communityShadersUI, *impl.context, width, height);
		auto* target = useUI ? communityShadersUI : backBuffer;
		{
			D3D11StateGuard guard(impl.context, impl.omUavCount);
			const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
			const FLOAT blendFactor[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
			impl.context->OMSetRenderTargets(1, &target, nullptr);
			impl.context->RSSetViewports(1, &vp);
			impl.context->RSSetState(impl.rasterizer);
			impl.context->OMSetBlendState(impl.blend, blendFactor, 0xFFFFFFFFu);
			impl.context->OMSetDepthStencilState(impl.depthStencil, 0);
			impl.context->IASetInputLayout(nullptr);
			impl.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			impl.context->VSSetShader(impl.vs, nullptr, 0);
			impl.context->PSSetShader(impl.ps, nullptr, 0);
			impl.context->GSSetShader(nullptr, nullptr, 0);
			impl.context->HSSetShader(nullptr, nullptr, 0);
			impl.context->DSSetShader(nullptr, nullptr, 0);
			impl.context->PSSetShaderResources(0, 1, &srv);
			impl.context->PSSetSamplers(0, 1, &impl.sampler);
			impl.context->Draw(3, 0);
			ID3D11ShaderResourceView* nullSrv = nullptr;
			impl.context->PSSetShaderResources(0, 1, &nullSrv);
			impl.TrackSubmissionLocked();
		}

		if (!impl.firstDrawLogged) {
			impl.firstDrawLogged = true;
			REX::INFO("D3D11OverlayRenderer: first overlay composite ({} slot {} serial {} -> {}x{}, target={})",
				ActiveTransportName(impl.ringTransport), frame->sharedSlot, frame->frameIndex, width, height,
				useUI ? "Community Shaders framebuffer" : "back buffer");
		}
		return true;
	}

	ActiveTransport D3D11OverlayRenderer::ActiveMode() const noexcept
	{
		std::scoped_lock lock(m_impl->drawMutex);
		return m_impl->ringTransport;
	}
}
