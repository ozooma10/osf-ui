#include "Skyrim/Composite/EngineD3D11.h"
#include "Skyrim/Composite/DxvkVulkanImporter.h"

#include "Core/EngineGraphics.h"
#include "Core/Log.h"
#include "Win32Util.h"

#include "RE/R/Renderer.h"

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
#include <REX/W32/Bridge.h>

#include <atomic>
#include <mutex>

namespace OSFUI::Skyrim
{
	namespace
	{
		std::mutex g_transportMutex;
		TransportPreference g_preference{ TransportPreference::Auto };
		bool g_allowDxvkVulkanInterop{ true };
		std::atomic_bool g_probed{ false };
		bool g_isDxvk{ false };
		bool g_dxvkInteropReady{ false };
		std::atomic_bool g_fallbackForced{ false };

		const RE::BSGraphics::RendererWindow& CurrentWindow(const RE::BSGraphics::RendererData& data) noexcept
		{
			const auto* window = RE::BSGraphics::Renderer::GetCurrentRenderWindow();
			return window ? *window : data.renderWindows[0];
		}

		void EnsureTransportProbed(ID3D11Device* a_device)
		{
			std::scoped_lock lock(g_transportMutex);
			if (g_probed || !a_device) return;
			const auto probe = DxvkVulkanImporter::Probe(a_device);
			g_isDxvk = probe.isDxvk;
			g_dxvkInteropReady = probe.vulkanInteropReady;
			g_probed = true;

			const auto mode = SelectSkyrimTransport({
				.dxvkDetected = g_isDxvk,
				.dxvkVulkanInteropReady = g_dxvkInteropReady,
				.runningUnderWine = osfui::win32::IsRunningUnderWine(),
				.fallbackForced = g_fallbackForced.load(std::memory_order_acquire),
				.allowDxvkVulkanInterop = g_allowDxvkVulkanInterop,
				.preference = g_preference,
			});
			REX::INFO("EngineD3D11: transport probe -> {} ({})", ActiveTransportName(mode), probe.detail);
		}
	}

	void EngineD3D11::Release() noexcept
	{
		osfui::win32::SafeRelease(swapChain);
		osfui::win32::SafeRelease(context);
		osfui::win32::SafeRelease(device);
		window = nullptr;
	}

	EngineD3D11 LocateEngineD3D11()
	{
		EngineD3D11 result{};

		auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
		if (!renderer) {
			return result;
		}
		auto& data = renderer->GetRuntimeData();
		auto* rawDevice = REX::W32::AsReal(data.forwarder);
		auto* rawContext = REX::W32::AsReal(data.context);
		if (!rawDevice) {
			rawDevice = REX::W32::AsReal(RE::BSGraphics::Renderer::GetDevice());
		}

		const auto& window = CurrentWindow(data);
		auto* rawSwapChain = REX::W32::AsReal(window.swapChain);
		HWND hwnd = reinterpret_cast<HWND>(window.hWnd);

		if (!rawDevice || !rawContext || !rawSwapChain) {
			return result;
		}
		if (!::IsWindow(hwnd)) {
			DXGI_SWAP_CHAIN_DESC desc{};
			if (SUCCEEDED(rawSwapChain->GetDesc(&desc))) {
				hwnd = desc.OutputWindow;
			}
		}

		rawDevice->AddRef();
		rawContext->AddRef();
		rawSwapChain->AddRef();

		result.device = rawDevice;
		result.context = rawContext;
		result.swapChain = rawSwapChain;
		result.window = hwnd;

		EnsureTransportProbed(result.device);
		return result;
	}

	ID3D11RenderTargetView* CommunityShadersView(IDXGISwapChain& swapChain) noexcept
	{
		auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
		if (!renderer) return nullptr;
		const auto& data = renderer->GetRuntimeData();
		if (REX::W32::AsReal(CurrentWindow(data).swapChain) != &swapChain) return nullptr;

		// HDRDisplay::SetUIBuffer publishes the target used by Skyrim's own UI.
		return REX::W32::AsReal(data.renderTargets[RE::RENDER_TARGET::kFRAMEBUFFER].RTV);
	}

	HWND LocateSkyrimWindow()
	{
		if (auto* renderWin = RE::BSGraphics::Renderer::GetCurrentRenderWindow()) {
			if (::IsWindow(reinterpret_cast<HWND>(renderWin->hWnd))) {
				return reinterpret_cast<HWND>(renderWin->hWnd);
			}
		}
		if (auto engine = LocateEngineD3D11()) {
			const HWND hwnd = engine.window;
			engine.Release();
			return ::IsWindow(hwnd) ? hwnd : nullptr;
		}
		return nullptr;
	}

	void ConfigureTransportOptions(std::string_view a_overrideName, bool a_allowDxvkVulkanInterop)
	{
		std::scoped_lock lock(g_transportMutex);
		g_preference = ParseTransportPreference(a_overrideName);
		g_allowDxvkVulkanInterop = a_allowDxvkVulkanInterop;
	}

	ActiveTransport CurrentTransportMode()
	{
		if (!g_probed) {
			if (auto engine = LocateEngineD3D11()) {
				engine.Release();
			}
		}
		std::scoped_lock lock(g_transportMutex);
		return SelectSkyrimTransport({
			.dxvkDetected = g_isDxvk,
			.dxvkVulkanInteropReady = g_dxvkInteropReady,
			.runningUnderWine = osfui::win32::IsRunningUnderWine(),
			.fallbackForced = g_fallbackForced.load(std::memory_order_acquire),
			.allowDxvkVulkanInterop = g_allowDxvkVulkanInterop,
			.preference = g_preference,
		});
	}

	bool IsDxvkActive()
	{
		if (!g_probed) {
			if (auto engine = LocateEngineD3D11()) {
				engine.Release();
			}
		}
		std::scoped_lock lock(g_transportMutex);
		return g_isDxvk;
	}
}

namespace OSFUI
{
	bool IsEngineGraphicsHealthy()
	{
		auto engine = Skyrim::LocateEngineD3D11();
		if (!engine) return false;
		const bool healthy = SUCCEEDED(engine.device->GetDeviceRemovedReason());
		engine.Release();
		return healthy;
	}

	std::optional<EngineAdapterLuid> QueryEngineAdapterLuid()
	{
		auto engine = Skyrim::LocateEngineD3D11();
		if (!engine) return std::nullopt;

		IDXGIDevice* dxgiDevice = nullptr;
		std::optional<EngineAdapterLuid> out;
		if (SUCCEEDED(engine.device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice))) && dxgiDevice) {
			IDXGIAdapter* adapter = nullptr;
			if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
				DXGI_ADAPTER_DESC desc{};
				if (SUCCEEDED(adapter->GetDesc(&desc))) {
					out = EngineAdapterLuid{
						.low = desc.AdapterLuid.LowPart,
						.high = static_cast<std::uint32_t>(desc.AdapterLuid.HighPart),
					};
				}
				adapter->Release();
			}
			dxgiDevice->Release();
		}
		engine.Release();
		return out;
	}

	bool PrefersSharedMemoryTransport()
	{
		return Skyrim::CurrentTransportMode() == Skyrim::ActiveTransport::SharedMemory;
	}

	void RequestSharedMemoryFallback(std::string_view a_reason)
	{
		if (!Skyrim::g_fallbackForced.exchange(true, std::memory_order_acq_rel)) {
			REX::WARN("EngineD3D11: switching overlay frame transport to shared-memory fallback ({})", a_reason);
		}
	}
}
