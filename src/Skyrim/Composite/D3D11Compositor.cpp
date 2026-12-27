#include "Skyrim/Composite/D3D11Compositor.h"
#include "Skyrim/Composite/D3D11OverlayRenderer.h"
#include "Skyrim/Composite/EngineD3D11.h"

#include "Core/EngineGraphics.h"
#include "Core/Log.h"
#include "Render/SharedFrameConsumer.h"
#include "Win32Util.h"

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
#include "Skyrim/Composite/D3D11Submission.h"

#include <atomic>
#include <mutex>

namespace OSFUI::Skyrim
{
	void NotifyFramePresent() noexcept;
}

namespace OSFUI
{
	namespace
	{
		using osfui::win32::SafeRelease;

		using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
		using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

		constexpr std::size_t kPresentSlot = 8;
		constexpr std::size_t kResizeBuffersSlot = 13;

		std::mutex g_hookMutex;
		std::atomic<PresentFn> g_origPresent{ nullptr };
		std::atomic<ResizeBuffersFn> g_origResizeBuffers{ nullptr };
		std::atomic<void*> g_activeCompositor{ nullptr };
		std::atomic<IDXGISwapChain*> g_gameSwapChain{};
		bool g_swapChainHooked{ false };

		template <class Fn>
		bool PatchVftSlot(void* a_object, std::size_t a_slot, Fn a_detour, std::atomic<Fn>& a_outOrig)
		{
			if (!a_object) return false;
			auto** vft = *reinterpret_cast<void***>(a_object);
			if (!vft) return false;
			void*& slot = vft[a_slot];
			if (slot == reinterpret_cast<void*>(a_detour)) return true;

			DWORD oldProtect = 0;
			if (!::VirtualProtect(&slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProtect)) {
				REX::ERROR("D3D11Compositor: VirtualProtect failed on VFT slot {} ({})", a_slot, ::GetLastError());
				return false;
			}
			a_outOrig.store(reinterpret_cast<Fn>(slot), std::memory_order_release);
			slot = reinterpret_cast<void*>(a_detour);
			DWORD ignored = 0;
			::VirtualProtect(&slot, sizeof(void*), oldProtect, &ignored);
			return true;
		}
	}

	struct D3D11Compositor::Impl
	{
		Skyrim::D3D11OverlayRenderer renderer;
		Skyrim::EngineD3D11 engine{};

		std::mutex rtvMutex;
		ID3D11RenderTargetView* backBufferRtv{ nullptr };
		std::uint32_t backBufferWidth{ 0 };
		std::uint32_t backBufferHeight{ 0 };
		bool setupAttempted{ false };
		bool setupOk{ false };
		bool communityShaders{ false };

		explicit Impl(std::shared_ptr<SharedFrameConsumer> a_frames)
			: renderer(std::move(a_frames), [](std::string_view a_reason) {
				  RequestSharedMemoryFallback(a_reason);
			  })
		{}

		~Impl()
		{
			if (g_activeCompositor.load(std::memory_order_acquire) == this) {
				g_activeCompositor.store(nullptr, std::memory_order_release);
			}
			ReleaseBackBuffer();
			renderer.Shutdown();
			engine.Release();
		}

		void ReleaseBackBuffer()
		{
			std::scoped_lock lock(rtvMutex);
			SafeRelease(backBufferRtv);
			backBufferWidth = 0;
			backBufferHeight = 0;
		}

		bool EnsureBackBufferRtvLocked(IDXGISwapChain* a_swapChain)
		{
			if (backBufferRtv) return true;
			if (!engine.device || !a_swapChain) return false;

			ID3D11Texture2D* backBuffer = nullptr;
			if (FAILED(a_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D),
					reinterpret_cast<void**>(&backBuffer))) || !backBuffer) {
				return false;
			}
			D3D11_TEXTURE2D_DESC desc{};
			backBuffer->GetDesc(&desc);

			D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			// Map typeless backbuffers cleanly; otherwise preserve the swapchain format.
			switch (desc.Format) {
				case DXGI_FORMAT_R8G8B8A8_TYPELESS: rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
				case DXGI_FORMAT_B8G8R8A8_TYPELESS: rtvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
				case DXGI_FORMAT_R16G16B16A16_TYPELESS: rtvDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; break;
				default: rtvDesc.Format = desc.Format; break;
			}

			const HRESULT hr = engine.device->CreateRenderTargetView(backBuffer, &rtvDesc, &backBufferRtv);
			backBuffer->Release();
			if (FAILED(hr) || !backBufferRtv) {
				REX::ERROR("D3D11Compositor: CreateRenderTargetView(backbuffer fmt={}) failed (0x{:08X})",
					static_cast<unsigned>(desc.Format), static_cast<std::uint32_t>(hr));
				return false;
			}
			backBufferWidth = desc.Width;
			backBufferHeight = desc.Height;
			return true;
		}

		void EnsureSetup()
		{
			if (setupAttempted) return;
			auto located = Skyrim::LocateEngineD3D11();
			if (!located) {
				return; // Renderer not initialized yet; retry next tick.
			}
			setupAttempted = true;
			engine = located;

			const auto transport = Skyrim::CurrentTransportMode();
			if (!renderer.Initialize(engine.device, engine.context, transport)) {
				REX::ERROR("D3D11Compositor: D3D11OverlayRenderer setup failed; overlay disabled");
				engine.Release();
				return;
			}
			if (!D3D11Compositor::EnsureSwapChainHookInstalled()) {
				REX::ERROR("D3D11Compositor: swapchain hook failed; overlay disabled");
				renderer.Shutdown();
				engine.Release();
				return;
			}
			communityShaders = ::GetModuleHandleW(L"CommunityShaders.dll") != nullptr;
			setupOk = true;
			g_activeCompositor.store(this, std::memory_order_release);
			REX::INFO("D3D11Compositor: armed (transport={}, communityShaders={})",
				Skyrim::ActiveTransportName(transport), communityShaders);
		}

		void OnPresent(IDXGISwapChain* a_swapChain)
		{
			if (!setupOk || a_swapChain != engine.swapChain || !renderer.IsVisible()) return;
			std::scoped_lock lock(rtvMutex);
			if (!EnsureBackBufferRtvLocked(a_swapChain)) return;
			// Draw once before chaining Present. CS owns the subsequent HDR conversion
			// and the separate UI layer submitted to FidelityFX on generated frames.
			auto* ui = communityShaders ? Skyrim::CommunityShadersView(*a_swapChain) : nullptr;
			(void)renderer.Composite(backBufferRtv, backBufferWidth, backBufferHeight, ui);
		}

		static HRESULT STDMETHODCALLTYPE PresentHook(IDXGISwapChain* a_swapChain, UINT a_syncInterval, UINT a_flags)
		{
			try {
				if (Skyrim::IsGamePresent(g_gameSwapChain.load(), a_swapChain, a_flags)) {
					if (auto* compositor = static_cast<Impl*>(g_activeCompositor.load(std::memory_order_acquire))) {
						compositor->OnPresent(a_swapChain);
					}
					Skyrim::NotifyFramePresent();
				}
			} catch (const std::exception& e) {
				REX::ERROR("D3D11Compositor: exception in PresentHook: {}", e.what());
			} catch (...) {
				REX::ERROR("D3D11Compositor: unknown exception in PresentHook");
			}
			const auto orig = g_origPresent.load(std::memory_order_acquire);
			return orig ? orig(a_swapChain, a_syncInterval, a_flags) : E_FAIL;
		}

		static HRESULT STDMETHODCALLTYPE ResizeBuffersHook(IDXGISwapChain* a_swapChain, UINT a_bufferCount,
			UINT a_width, UINT a_height, DXGI_FORMAT a_newFormat, UINT a_flags)
		{
			try {
				if (auto* compositor = static_cast<Impl*>(g_activeCompositor.load(std::memory_order_acquire));
					compositor && compositor->engine.swapChain == a_swapChain) {
					compositor->ReleaseBackBuffer();
				}
			} catch (...) {
			}
			const auto orig = g_origResizeBuffers.load(std::memory_order_acquire);
			return orig ? orig(a_swapChain, a_bufferCount, a_width, a_height, a_newFormat, a_flags) : E_FAIL;
		}
	};

	bool D3D11Compositor::EnsureSwapChainHookInstalled()
	{
		std::scoped_lock lock(g_hookMutex);
		if (g_swapChainHooked) return true;
		auto engine = Skyrim::LocateEngineD3D11();
		if (!engine) return false;

		// A partial install may already be wrapped by a later hook.
		g_gameSwapChain.store(engine.swapChain);
		const bool presentOk = g_origPresent.load() || PatchVftSlot(engine.swapChain, kPresentSlot, &Impl::PresentHook, g_origPresent);
		const bool resizeOk = presentOk && PatchVftSlot(engine.swapChain, kResizeBuffersSlot, &Impl::ResizeBuffersHook, g_origResizeBuffers);
		engine.Release();
		if (!resizeOk) return false;
		g_swapChainHooked = true;
		REX::INFO("D3D11Compositor: hooked IDXGISwapChain::Present & ResizeBuffers");
		return true;
	}

	D3D11Compositor::D3D11Compositor(std::shared_ptr<SharedFrameConsumer> a_frames)
		: m_impl(std::make_unique<Impl>(std::move(a_frames)))
	{}

	D3D11Compositor::~D3D11Compositor() = default;

	void D3D11Compositor::Update()
	{
		m_impl->EnsureSetup();
		if (m_impl->setupOk) {
			m_impl->renderer.Update();
		}
	}

	void D3D11Compositor::SetVisible(bool a_visible)
	{
		m_impl->renderer.SetVisible(a_visible);
	}

	void D3D11Compositor::SetFullscreenSource(std::shared_ptr<SurfaceFrames>)
	{
		// World Screens fullscreen surfaces are Starfield-only (OSFUI_WORLD_VIEWS=0 on Skyrim).
	}

	bool D3D11Compositor::RevealFrameReady(std::uint32_t a_width, std::uint32_t a_height) const
	{
		return m_impl->setupOk && m_impl->renderer.RevealFrameReady(a_width, a_height);
	}

	bool D3D11Compositor::PreparedFrameReady(std::uint32_t a_width, std::uint32_t a_height) const
	{
		return m_impl->setupOk && m_impl->renderer.PreparedFrameReady(a_width, a_height);
	}
}
