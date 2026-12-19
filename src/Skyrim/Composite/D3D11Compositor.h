#pragma once

#include <cstdint>
#include <memory>

namespace OSFUI
{
	class SharedFrameConsumer;
	class SurfaceFrames;

	// Skyrim D3D11 / DXVK swapchain compositor matching D3D12Compositor's Runtime interface.
	class D3D11Compositor final
	{
	public:
		explicit D3D11Compositor(std::shared_ptr<SharedFrameConsumer> a_frames);
		~D3D11Compositor();
		D3D11Compositor(const D3D11Compositor&) = delete;
		D3D11Compositor& operator=(const D3D11Compositor&) = delete;

		void Update();
		void SetVisible(bool a_visible);
		void SetFullscreenSource(std::shared_ptr<SurfaceFrames> a_source);
		[[nodiscard]] bool RevealFrameReady(std::uint32_t a_width, std::uint32_t a_height) const;
		[[nodiscard]] bool PreparedFrameReady(std::uint32_t a_width, std::uint32_t a_height) const;

		// Installs the IDXGISwapChain::Present/ResizeBuffers hooks early so frame ticks can be pumped.
		static bool EnsureSwapChainHookInstalled();

	private:
		struct Impl;
		std::unique_ptr<Impl> m_impl;
	};
}
