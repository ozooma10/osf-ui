#pragma once

#include <cstdint>
#include <memory>

struct ID3D12GraphicsCommandList;
struct ID3D12Resource;
struct D3D12_RESOURCE_DESC;

namespace OSFUI
{
	class SharedFrameConsumer;
	class SurfaceFrames;
	// Records the webview2 overlay quad into the UI pass target selected by UiPass.
	bool OverlayDrawRequested();
	bool RecordOverlayIntoRenderTarget(ID3D12GraphicsCommandList* a_list, ID3D12Resource* a_buffer, const D3D12_RESOURCE_DESC& a_desc);

	// Prevents D3D12Compositor's ExecuteCommandLists hook from intercepting internal
	// SurfaceFrames copy submissions that manage their own fence and SharedFrameConsumer state.
	class ScopedIgnoreCompositorSubmit final
	{
	public:
		ScopedIgnoreCompositorSubmit() noexcept;
		~ScopedIgnoreCompositorSubmit() noexcept;
		ScopedIgnoreCompositorSubmit(const ScopedIgnoreCompositorSubmit&) = delete;
		ScopedIgnoreCompositorSubmit& operator=(const ScopedIgnoreCompositorSubmit&) = delete;
	};

	class D3D12Compositor final
	{
	public:
		explicit D3D12Compositor(std::shared_ptr<SharedFrameConsumer> a_frames);
		~D3D12Compositor();

		void Update();
		[[nodiscard]] bool Failed() const;
		[[nodiscard]] bool FullscreenFailed() const;
		void SetVisible(bool a_visible);
		// Tick thread. While set, the UI pass draws this surface letterboxed over black instead of the overlay.
		void SetFullscreenSource(std::shared_ptr<SurfaceFrames> a_source);
		bool RevealFrameReady(std::uint32_t a_width, std::uint32_t a_height) const;
		bool PreparedFrameReady(std::uint32_t a_width, std::uint32_t a_height) const;

	private:
		friend bool OverlayDrawRequested();
		friend bool RecordOverlayIntoRenderTarget(ID3D12GraphicsCommandList*, ID3D12Resource*, const D3D12_RESOURCE_DESC&);
		struct Impl;
		std::unique_ptr<Impl> m_impl;
	};
}
