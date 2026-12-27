#pragma once

#include <cstdint>
#include <string>

#include "Skyrim/Composite/TransportPolicy.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct IDXGISwapChain;
struct HWND__;
using HWND = HWND__*;

namespace OSFUI::Skyrim
{
	struct EngineD3D11
	{
		ID3D11Device*        device{ nullptr };
		ID3D11DeviceContext* context{ nullptr };
		IDXGISwapChain*      swapChain{ nullptr };
		HWND                 window{ nullptr };

		explicit operator bool() const noexcept { return device && context && swapChain; }

		void Release() noexcept;
	};

	EngineD3D11 LocateEngineD3D11();

	// Borrowed for the current game Present only. CS can redirect the RTV without
	// changing the framebuffer texture or SRV, including when frame generation pauses.
	[[nodiscard]] ID3D11RenderTargetView* CommunityShadersView(IDXGISwapChain& swapChain) noexcept;

	void ConfigureTransportOptions(std::string_view a_overrideName, bool a_allowDxvkVulkanInterop);
	[[nodiscard]] ActiveTransport CurrentTransportMode();
	[[nodiscard]] bool IsDxvkActive();
	[[nodiscard]] HWND LocateSkyrimWindow();
}
