#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "Render/SharedTextureTransport.h"

struct ID3D11Device;
struct ID3D11ShaderResourceView;

namespace OSFUI::Skyrim
{
	// Zero-copy D3D11-NT-handle -> DXVK VkImage importer via IDXGIVkInteropDevice +
	// VK_KHR_external_memory_win32 + VK_KHR_external_semaphore_win32.
	class DxvkVulkanImporter final
	{
	public:
		struct ProbeResult
		{
			bool isDxvk{ false };
			bool vulkanInteropReady{ false };
			std::string detail;
		};

		DxvkVulkanImporter();
		~DxvkVulkanImporter();
		DxvkVulkanImporter(const DxvkVulkanImporter&) = delete;
		DxvkVulkanImporter& operator=(const DxvkVulkanImporter&) = delete;

		[[nodiscard]] static ProbeResult Probe(ID3D11Device* a_device);

		bool AdoptRing(ID3D11Device* a_device, const SharedRingDesc& a_ring);
		// Copies slot -> DXVK destination texture when serial advances, waiting on the external timeline fence.
		bool PrepareSlot(std::uint32_t a_slot, std::uint64_t a_serial);
		[[nodiscard]] ID3D11ShaderResourceView* DestinationSrv() const noexcept;
		[[nodiscard]] std::uint64_t ProducedSerial() const noexcept;
		[[nodiscard]] bool IsReady() const noexcept;
		void Release();

	private:
		struct Impl;
		std::unique_ptr<Impl> m_impl;
	};
}
