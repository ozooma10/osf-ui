#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

#include "Skyrim/Composite/TransportPolicy.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;

namespace OSFUI
{
	class SharedFrameConsumer;
}

namespace OSFUI::Skyrim
{
	// Pure D3D11 overlay compositor core (engine-free for headless WARP unit tests).
	// Consumes SharedFrameConsumer rings via NativeD3D11, DxvkVulkanInterop, or SharedMemory
	// and blends a premultiplied-alpha fullscreen quad onto the target RTV while preserving all D3D11 state.
	class D3D11OverlayRenderer final
	{
	public:
		using FallbackCallback = std::function<void(std::string_view)>;

		explicit D3D11OverlayRenderer(std::shared_ptr<SharedFrameConsumer> a_frames,
			FallbackCallback a_onFallback = nullptr);
		~D3D11OverlayRenderer();
		D3D11OverlayRenderer(const D3D11OverlayRenderer&) = delete;
		D3D11OverlayRenderer& operator=(const D3D11OverlayRenderer&) = delete;

		bool Initialize(ID3D11Device* a_device, ID3D11DeviceContext* a_context, ActiveTransport a_transport);
		void Shutdown();

		// Retires completed GPU reads and adopts any newly announced shared ring.
		void Update();
		void SetVisible(bool a_visible) noexcept;
		[[nodiscard]] bool IsVisible() const noexcept;
		[[nodiscard]] bool RevealFrameReady(std::uint32_t a_width, std::uint32_t a_height) const;
		[[nodiscard]] bool PreparedFrameReady(std::uint32_t a_width, std::uint32_t a_height) const;

		// Composites the latest ready frame into a_rtv. Returns true when a quad was drawn.
		bool Composite(ID3D11RenderTargetView* a_rtv, std::uint32_t a_width, std::uint32_t a_height);

		[[nodiscard]] ActiveTransport ActiveMode() const noexcept;

	private:
		struct Impl;
		std::unique_ptr<Impl> m_impl;
	};
}
