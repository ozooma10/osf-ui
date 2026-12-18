#include "Skyrim/Composite/DxvkVulkanImporter.h"
#include "Skyrim/Composite/DxvkInterop.h"

#include "Core/Log.h"
#include "Win32Util.h"

#include <array>
#include <format>

namespace OSFUI::Skyrim
{
	namespace
	{
		using namespace OSFUI::Vk;
		using osfui::win32::SafeRelease;

		struct VkFns
		{
			HMODULE vulkanModule{ nullptr };
			PFN_vkGetInstanceProcAddr getInstanceProcAddr{ nullptr };
			PFN_vkGetDeviceProcAddr getDeviceProcAddr{ nullptr };
			PFN_vkCreateImage createImage{ nullptr };
			PFN_vkDestroyImage destroyImage{ nullptr };
			PFN_vkGetImageMemoryRequirements getImageMemoryRequirements{ nullptr };
			PFN_vkAllocateMemory allocateMemory{ nullptr };
			PFN_vkFreeMemory freeMemory{ nullptr };
			PFN_vkBindImageMemory bindImageMemory{ nullptr };
			PFN_vkGetMemoryWin32HandlePropertiesKHR getMemoryWin32HandleProperties{ nullptr };
			PFN_vkCreateSemaphore createSemaphore{ nullptr };
			PFN_vkDestroySemaphore destroySemaphore{ nullptr };
			PFN_vkImportSemaphoreWin32HandleKHR importSemaphoreWin32Handle{ nullptr };
			PFN_vkGetSemaphoreCounterValue getSemaphoreCounterValue{ nullptr };
			PFN_vkCreateFence createFence{ nullptr };
			PFN_vkDestroyFence destroyFence{ nullptr };
			PFN_vkWaitForFences waitForFences{ nullptr };
			PFN_vkResetFences resetFences{ nullptr };
			PFN_vkCreateCommandPool createCommandPool{ nullptr };
			PFN_vkDestroyCommandPool destroyCommandPool{ nullptr };
			PFN_vkAllocateCommandBuffers allocateCommandBuffers{ nullptr };
			PFN_vkResetCommandBuffer resetCommandBuffer{ nullptr };
			PFN_vkBeginCommandBuffer beginCommandBuffer{ nullptr };
			PFN_vkEndCommandBuffer endCommandBuffer{ nullptr };
			PFN_vkCmdPipelineBarrier cmdPipelineBarrier{ nullptr };
			PFN_vkCmdCopyImage cmdCopyImage{ nullptr };
			PFN_vkQueueSubmit queueSubmit{ nullptr };

			[[nodiscard]] bool Complete() const noexcept
			{
				return getDeviceProcAddr && createImage && destroyImage && getImageMemoryRequirements &&
					allocateMemory && freeMemory && bindImageMemory && getMemoryWin32HandleProperties &&
					createSemaphore && destroySemaphore && importSemaphoreWin32Handle && getSemaphoreCounterValue &&
					createFence && destroyFence && waitForFences && resetFences &&
					createCommandPool && destroyCommandPool && allocateCommandBuffers && resetCommandBuffer &&
					beginCommandBuffer && endCommandBuffer && cmdPipelineBarrier && cmdCopyImage && queueSubmit;
			}
		};

		bool ResolveVulkanFns(ID3D11Device* a_d3dDevice, VkInstance a_instance, VkDevice a_vkDevice, VkFns& a_out, std::string& a_error)
		{
			a_out = {};

			// Prefer DXVK's own factory entry point if available.
			IDXGIDevice* dxgiDev = nullptr;
			if (SUCCEEDED(a_d3dDevice->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDev))) && dxgiDev) {
				IDXGIAdapter* adapter = nullptr;
				if (SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && adapter) {
					IDXGIVkInteropFactory* vkFactory = nullptr;
					if (SUCCEEDED(adapter->GetParent(__uuidof(IDXGIVkInteropFactory), reinterpret_cast<void**>(&vkFactory))) && vkFactory) {
						VkInstance factoryInstance = nullptr;
						vkFactory->GetVulkanInstance(&factoryInstance, &a_out.getInstanceProcAddr);
						vkFactory->Release();
					}
					adapter->Release();
				}
				dxgiDev->Release();
			}

			if (!a_out.getInstanceProcAddr) {
				a_out.vulkanModule = ::GetModuleHandleW(L"vulkan-1.dll");
				if (!a_out.vulkanModule) {
					a_out.vulkanModule = ::LoadLibraryW(L"vulkan-1.dll");
				}
				if (a_out.vulkanModule) {
					a_out.getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
						::GetProcAddress(a_out.vulkanModule, "vkGetInstanceProcAddr"));
				}
			}
			if (!a_out.getInstanceProcAddr) {
				a_error = "vkGetInstanceProcAddr unavailable";
				return false;
			}

			a_out.getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
				a_out.getInstanceProcAddr(a_instance, "vkGetDeviceProcAddr"));
			if (!a_out.getDeviceProcAddr) {
				a_error = "vkGetDeviceProcAddr unavailable";
				return false;
			}

			const auto load = [&](auto& a_fn, const char* a_name) {
				a_fn = reinterpret_cast<std::remove_reference_t<decltype(a_fn)>>(
					a_out.getDeviceProcAddr(a_vkDevice, a_name));
			};
			load(a_out.createImage, "vkCreateImage");
			load(a_out.destroyImage, "vkDestroyImage");
			load(a_out.getImageMemoryRequirements, "vkGetImageMemoryRequirements");
			load(a_out.allocateMemory, "vkAllocateMemory");
			load(a_out.freeMemory, "vkFreeMemory");
			load(a_out.bindImageMemory, "vkBindImageMemory");
			load(a_out.getMemoryWin32HandleProperties, "vkGetMemoryWin32HandlePropertiesKHR");
			load(a_out.createSemaphore, "vkCreateSemaphore");
			load(a_out.destroySemaphore, "vkDestroySemaphore");
			load(a_out.importSemaphoreWin32Handle, "vkImportSemaphoreWin32HandleKHR");
			load(a_out.getSemaphoreCounterValue, "vkGetSemaphoreCounterValue");
			if (!a_out.getSemaphoreCounterValue) {
				load(a_out.getSemaphoreCounterValue, "vkGetSemaphoreCounterValueKHR");
			}
			load(a_out.createFence, "vkCreateFence");
			load(a_out.destroyFence, "vkDestroyFence");
			load(a_out.waitForFences, "vkWaitForFences");
			load(a_out.resetFences, "vkResetFences");
			load(a_out.createCommandPool, "vkCreateCommandPool");
			load(a_out.destroyCommandPool, "vkDestroyCommandPool");
			load(a_out.allocateCommandBuffers, "vkAllocateCommandBuffers");
			load(a_out.resetCommandBuffer, "vkResetCommandBuffer");
			load(a_out.beginCommandBuffer, "vkBeginCommandBuffer");
			load(a_out.endCommandBuffer, "vkEndCommandBuffer");
			load(a_out.cmdPipelineBarrier, "vkCmdPipelineBarrier");
			load(a_out.cmdCopyImage, "vkCmdCopyImage");
			load(a_out.queueSubmit, "vkQueueSubmit");

			if (!a_out.getMemoryWin32HandleProperties) {
				a_error = "VK_KHR_external_memory_win32 is not enabled on DXVK's VkDevice";
				return false;
			}
			if (!a_out.importSemaphoreWin32Handle) {
				a_error = "VK_KHR_external_semaphore_win32 is not enabled on DXVK's VkDevice";
				return false;
			}
			if (!a_out.getSemaphoreCounterValue) {
				a_error = "Vulkan timeline semaphore counter query unavailable";
				return false;
			}
			if (!a_out.Complete()) {
				a_error = "required Vulkan device entry points unavailable";
				return false;
			}
			return true;
		}
	}

	struct DxvkVulkanImporter::Impl
	{
		IDXGIVkInteropDevice* interopDevice{ nullptr };
		VkInstance vkInstance{ nullptr };
		VkPhysicalDevice vkPhysDev{ nullptr };
		VkDevice vkDevice{ nullptr };
		VkQueue vkQueue{ nullptr };
		std::uint32_t queueFamilyIndex{ 0 };
		VkFns vk{};

		ID3D11Texture2D* dstTexture{ nullptr };
		ID3D11ShaderResourceView* dstSrv{ nullptr };
		IDXGIVkInteropSurface* dstSurface{ nullptr };
		VkImage dstVkImage{ kNullHandle };

		std::array<VkImage, SharedRingDesc::kMaxSlots> srcImages{};
		std::array<VkDeviceMemory, SharedRingDesc::kMaxSlots> srcMemories{};
		std::uint32_t slotCount{ 0 };
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };

		VkSemaphore produceSemaphore{ kNullHandle };
		VkCommandPool cmdPool{ kNullHandle };
		VkCommandBuffer cmdBuffer{ nullptr };
		VkFence copyFence{ kNullHandle };
		bool copySubmitted{ false };
		std::uint64_t copiedSerial{ 0 };

		bool Release(std::uint64_t a_timeout = 0)
		{
			if (vkDevice && vk.waitForFences && copyFence != kNullHandle && copySubmitted) {
				const auto wait = vk.waitForFences(vkDevice, 1, &copyFence, 1, a_timeout);
				if (!CopyResourcesIdle(wait)) {
					slotCount = 0;  // Keep all objects and the device alive until a later release.
					return false;
				}
				copySubmitted = false;
			}
			if (vkDevice) {
				if (copyFence != kNullHandle && vk.destroyFence) {
					vk.destroyFence(vkDevice, copyFence, nullptr);
				}
				if (cmdPool != kNullHandle && vk.destroyCommandPool) {
					vk.destroyCommandPool(vkDevice, cmdPool, nullptr);
				}
				if (produceSemaphore != kNullHandle && vk.destroySemaphore) {
					vk.destroySemaphore(vkDevice, produceSemaphore, nullptr);
				}
				for (std::size_t i = 0; i < SharedRingDesc::kMaxSlots; ++i) {
					if (srcImages[i] != kNullHandle && vk.destroyImage) {
						vk.destroyImage(vkDevice, srcImages[i], nullptr);
					}
					if (srcMemories[i] != kNullHandle && vk.freeMemory) {
						vk.freeMemory(vkDevice, srcMemories[i], nullptr);
					}
					srcImages[i] = kNullHandle;
					srcMemories[i] = kNullHandle;
				}
			}
			copyFence = kNullHandle;
			cmdPool = kNullHandle;
			cmdBuffer = nullptr;
			produceSemaphore = kNullHandle;
			dstVkImage = kNullHandle;
			SafeRelease(dstSurface);
			SafeRelease(dstSrv);
			SafeRelease(dstTexture);
			SafeRelease(interopDevice);
			vkInstance = nullptr;
			vkPhysDev = nullptr;
			vkDevice = nullptr;
			vkQueue = nullptr;
			queueFamilyIndex = 0;
			slotCount = 0;
			width = 0;
			height = 0;
			copiedSerial = 0;
			vk = {};
			return true;
		}
	};

	DxvkVulkanImporter::DxvkVulkanImporter() : m_impl(std::make_unique<Impl>()) {}
	DxvkVulkanImporter::~DxvkVulkanImporter()
	{
		// Final shutdown has no later tick. Never free a pending command buffer.
		if (!m_impl->Release(2'000'000'000ull)) {
			REX::ERROR("DxvkVulkanImporter: fence completion unknown, retaining GPU resources");
		}
	}

	DxvkVulkanImporter::ProbeResult DxvkVulkanImporter::Probe(ID3D11Device* a_device)
	{
		ProbeResult out{};
		if (!a_device) {
			out.detail = "null D3D11 device";
			return out;
		}
		IDXGIVkInteropDevice* interop = nullptr;
		if (FAILED(a_device->QueryInterface(__uuidof(IDXGIVkInteropDevice), reinterpret_cast<void**>(&interop))) || !interop) {
			out.detail = "native D3D11 device (IDXGIVkInteropDevice absent)";
			return out;
		}
		out.isDxvk = true;

		VkInstance instance = nullptr;
		VkPhysicalDevice physDev = nullptr;
		VkDevice vkDevice = nullptr;
		interop->GetVulkanHandles(&instance, &physDev, &vkDevice);
		interop->Release();

		if (!instance || !physDev || !vkDevice) {
			out.detail = "DXVK returned null Vulkan handles";
			return out;
		}

		VkFns fns{};
		std::string error;
		if (!ResolveVulkanFns(a_device, instance, vkDevice, fns, error)) {
			out.detail = std::move(error);
			return out;
		}

		out.vulkanInteropReady = true;
		out.detail = "DXVK IDXGIVkInteropDevice + VK_KHR_external_memory_win32 + VK_KHR_external_semaphore_win32 available";
		return out;
	}

	bool DxvkVulkanImporter::AdoptRing(ID3D11Device* a_device, const SharedRingDesc& a_ring)
	{
		if (!m_impl->Release()) return false;
		if (!a_device || a_ring.IsSharedMemory() || a_ring.slotCount == 0 ||
			a_ring.slotCount > SharedRingDesc::kMaxSlots || !a_ring.produceFence ||
			a_ring.width == 0 || a_ring.height == 0) {
			return false;
		}

		auto& impl = *m_impl;
		if (FAILED(a_device->QueryInterface(__uuidof(IDXGIVkInteropDevice),
				reinterpret_cast<void**>(&impl.interopDevice))) || !impl.interopDevice) {
			return false;
		}
		impl.interopDevice->GetVulkanHandles(&impl.vkInstance, &impl.vkPhysDev, &impl.vkDevice);
		impl.interopDevice->GetSubmissionQueue(&impl.vkQueue, &impl.queueFamilyIndex);
		if (!impl.vkInstance || !impl.vkPhysDev || !impl.vkDevice || !impl.vkQueue) {
			Release();
			return false;
		}

		std::string error;
		if (!ResolveVulkanFns(a_device, impl.vkInstance, impl.vkDevice, impl.vk, error)) {
			REX::WARN("DxvkVulkanImporter: {}", error);
			Release();
			return false;
		}

		// Create the DXVK-owned destination D3D11 texture that D3D11OverlayRenderer samples.
		D3D11_TEXTURE2D_DESC dstDesc{};
		dstDesc.Width = a_ring.width;
		dstDesc.Height = a_ring.height;
		dstDesc.MipLevels = 1;
		dstDesc.ArraySize = 1;
		dstDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		dstDesc.SampleDesc.Count = 1;
		dstDesc.Usage = D3D11_USAGE_DEFAULT;
		dstDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(a_device->CreateTexture2D(&dstDesc, nullptr, &impl.dstTexture)) || !impl.dstTexture) {
			REX::WARN("DxvkVulkanImporter: failed to create DXVK destination texture");
			Release();
			return false;
		}
		if (FAILED(a_device->CreateShaderResourceView(impl.dstTexture, nullptr, &impl.dstSrv)) || !impl.dstSrv) {
			REX::WARN("DxvkVulkanImporter: failed to create DXVK destination SRV");
			Release();
			return false;
		}
		if (FAILED(impl.dstTexture->QueryInterface(__uuidof(IDXGIVkInteropSurface),
				reinterpret_cast<void**>(&impl.dstSurface))) || !impl.dstSurface) {
			REX::WARN("DxvkVulkanImporter: DXVK destination texture lacks IDXGIVkInteropSurface");
			Release();
			return false;
		}
		if (FAILED(impl.dstSurface->GetVulkanImageInfo(&impl.dstVkImage, nullptr, nullptr)) ||
			impl.dstVkImage == kNullHandle) {
			REX::WARN("DxvkVulkanImporter: GetVulkanImageInfo failed");
			Release();
			return false;
		}

		// Import browser host D3D11 shared NT texture handles directly into Vulkan images.
		for (std::uint32_t i = 0; i < a_ring.slotCount; ++i) {
			if (!a_ring.slotHandles[i]) {
				Release();
				return false;
			}
			VkExternalMemoryImageCreateInfo extInfo{
				.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
				.pNext = nullptr,
				.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
			};
			VkImageCreateInfo imgInfo{
				.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
				.pNext = &extInfo,
				.flags = 0,
				.imageType = VK_IMAGE_TYPE_2D,
				.format = VK_FORMAT_B8G8R8A8_UNORM,
				.extent = { a_ring.width, a_ring.height, 1 },
				.mipLevels = 1,
				.arrayLayers = 1,
				.samples = VK_SAMPLE_COUNT_1_BIT,
				.tiling = VK_IMAGE_TILING_OPTIMAL,
				.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
				.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
				.queueFamilyIndexCount = 0,
				.pQueueFamilyIndices = nullptr,
				.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			};
			if (const VkResult res = impl.vk.createImage(impl.vkDevice, &imgInfo, nullptr, &impl.srcImages[i]);
				res != VK_SUCCESS) {
				REX::WARN("DxvkVulkanImporter: vkCreateImage(slot {}) failed ({})", i, res);
				Release();
				return false;
			}

			VkMemoryRequirements reqs{};
			impl.vk.getImageMemoryRequirements(impl.vkDevice, impl.srcImages[i], &reqs);

			VkMemoryWin32HandlePropertiesKHR handleProps{
				.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR,
				.pNext = nullptr,
				.memoryTypeBits = 0,
			};
			if (const VkResult res = impl.vk.getMemoryWin32HandleProperties(
					impl.vkDevice, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
					a_ring.slotHandles[i], &handleProps);
				res != VK_SUCCESS) {
				REX::WARN("DxvkVulkanImporter: vkGetMemoryWin32HandlePropertiesKHR(slot {}) failed ({})", i, res);
				Release();
				return false;
			}

			const auto memType = SelectMemoryTypeIndex(reqs.memoryTypeBits, handleProps.memoryTypeBits);
			if (memType == ~0u) {
				REX::WARN("DxvkVulkanImporter: no compatible Vulkan memory type (image=0x{:X}, handle=0x{:X})",
					reqs.memoryTypeBits, handleProps.memoryTypeBits);
				Release();
				return false;
			}

			VkMemoryDedicatedAllocateInfo dedicated{
				.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
				.pNext = nullptr,
				.image = impl.srcImages[i],
				.buffer = kNullHandle,
			};
			VkImportMemoryWin32HandleInfoKHR importInfo{
				.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
				.pNext = &dedicated,
				.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
				.handle = a_ring.slotHandles[i],
				.name = nullptr,
			};
			VkMemoryAllocateInfo allocInfo{
				.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
				.pNext = &importInfo,
				.allocationSize = reqs.size,
				.memoryTypeIndex = memType,
			};
			if (const VkResult res = impl.vk.allocateMemory(impl.vkDevice, &allocInfo, nullptr, &impl.srcMemories[i]);
				res != VK_SUCCESS) {
				REX::WARN("DxvkVulkanImporter: vkAllocateMemory(slot {}) failed ({})", i, res);
				Release();
				return false;
			}
			if (const VkResult res = impl.vk.bindImageMemory(impl.vkDevice, impl.srcImages[i], impl.srcMemories[i], 0);
				res != VK_SUCCESS) {
				REX::WARN("DxvkVulkanImporter: vkBindImageMemory(slot {}) failed ({})", i, res);
				Release();
				return false;
			}
		}

		// Import the shared D3D11 produce fence as a Vulkan timeline semaphore.
		VkSemaphoreTypeCreateInfo typeInfo{
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
			.pNext = nullptr,
			.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
			.initialValue = 0,
		};
		VkSemaphoreCreateInfo semInfo{
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
			.pNext = &typeInfo,
			.flags = 0,
		};
		if (const VkResult res = impl.vk.createSemaphore(impl.vkDevice, &semInfo, nullptr, &impl.produceSemaphore);
			res != VK_SUCCESS) {
			REX::WARN("DxvkVulkanImporter: vkCreateSemaphore(timeline) failed ({})", res);
			Release();
			return false;
		}

		VkImportSemaphoreWin32HandleInfoKHR importSem{
			.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR,
			.pNext = nullptr,
			.semaphore = impl.produceSemaphore,
			.flags = 0,
			.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT,
			.handle = a_ring.produceFence,
			.name = nullptr,
		};
		if (const VkResult res = impl.vk.importSemaphoreWin32Handle(impl.vkDevice, &importSem);
			res != VK_SUCCESS) {
			REX::WARN("DxvkVulkanImporter: vkImportSemaphoreWin32HandleKHR failed ({})", res);
			Release();
			return false;
		}

		// Allocate command pool, single reusable command buffer, and completion fence.
		VkCommandPoolCreateInfo poolInfo{
			.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
			.pNext = nullptr,
			.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
			.queueFamilyIndex = impl.queueFamilyIndex,
		};
		if (const VkResult res = impl.vk.createCommandPool(impl.vkDevice, &poolInfo, nullptr, &impl.cmdPool);
			res != VK_SUCCESS) {
			REX::WARN("DxvkVulkanImporter: vkCreateCommandPool failed ({})", res);
			Release();
			return false;
		}
		VkCommandBufferAllocateInfo cbInfo{
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
			.pNext = nullptr,
			.commandPool = impl.cmdPool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
			.commandBufferCount = 1,
		};
		if (const VkResult res = impl.vk.allocateCommandBuffers(impl.vkDevice, &cbInfo, &impl.cmdBuffer);
			res != VK_SUCCESS) {
			REX::WARN("DxvkVulkanImporter: vkAllocateCommandBuffers failed ({})", res);
			Release();
			return false;
		}
		VkFenceCreateInfo fenceInfo{
			.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
			.pNext = nullptr,
			.flags = 0,
		};
		if (const VkResult res = impl.vk.createFence(impl.vkDevice, &fenceInfo, nullptr, &impl.copyFence);
			res != VK_SUCCESS) {
			REX::WARN("DxvkVulkanImporter: vkCreateFence failed ({})", res);
			Release();
			return false;
		}

		impl.slotCount = a_ring.slotCount;
		impl.width = a_ring.width;
		impl.height = a_ring.height;
		impl.copiedSerial = 0;
		REX::INFO("DxvkVulkanImporter: zero-copy Vulkan ring ready {}x{} ({} slots, queue family {})",
			impl.width, impl.height, impl.slotCount, impl.queueFamilyIndex);
		return true;
	}

	bool DxvkVulkanImporter::PrepareSlot(std::uint32_t a_slot, std::uint64_t a_serial)
	{
		auto& impl = *m_impl;
		if (!IsReady() || a_slot >= impl.slotCount) return false;
		if (impl.copiedSerial == a_serial) return true;

		if (impl.copySubmitted) {
			if (impl.vk.waitForFences(impl.vkDevice, 1, &impl.copyFence, 1, 2'000'000'000ull) != VK_SUCCESS) {
				return false;
			}
			if (impl.vk.resetFences(impl.vkDevice, 1, &impl.copyFence) != VK_SUCCESS) return false;
			impl.copySubmitted = false;
		}

		// Flush DXVK D3D11 work so destination image layout and previous reads are synchronized.
		impl.interopDevice->FlushRenderingCommands();

		VkImage dstImage = kNullHandle;
		VkImageLayout dstLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (FAILED(impl.dstSurface->GetVulkanImageInfo(&dstImage, &dstLayout, nullptr)) || dstImage == kNullHandle) {
			return false;
		}
		if (dstLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
			dstLayout = VK_IMAGE_LAYOUT_GENERAL;
		}

		if (impl.vk.resetCommandBuffer(impl.cmdBuffer, 0) != VK_SUCCESS) return false;
		VkCommandBufferBeginInfo beginInfo{
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
			.pNext = nullptr,
			.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
			.pInheritanceInfo = nullptr,
		};
		if (impl.vk.beginCommandBuffer(impl.cmdBuffer, &beginInfo) != VK_SUCCESS) return false;

		const VkImageSubresourceRange colorRange{
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel = 0,
			.levelCount = 1,
			.baseArrayLayer = 0,
			.layerCount = 1,
		};

		const VkImageMemoryBarrier preBarriers[2] = {
			ExternalCopyBarrier(impl.srcImages[a_slot], impl.queueFamilyIndex, true),
			{
				.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
				.pNext = nullptr,
				.srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
				.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
				.oldLayout = dstLayout,
				.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
				.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
				.image = dstImage,
				.subresourceRange = colorRange,
			},
		};
		impl.vk.cmdPipelineBarrier(
			impl.cmdBuffer,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT,
			0, 0, nullptr, 0, nullptr, 2, preBarriers);

		const VkImageCopy copyRegion{
			.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
			.srcOffset = { 0, 0, 0 },
			.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
			.dstOffset = { 0, 0, 0 },
			.extent = { impl.width, impl.height, 1 },
		};
		impl.vk.cmdCopyImage(
			impl.cmdBuffer,
			impl.srcImages[a_slot], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			1, &copyRegion);

		const VkImageMemoryBarrier postBarriers[2] = {
			ExternalCopyBarrier(impl.srcImages[a_slot], impl.queueFamilyIndex, false),
			{
				.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
				.pNext = nullptr,
				.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
				.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				.newLayout = dstLayout,
				.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
				.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
				.image = dstImage,
				.subresourceRange = colorRange,
			},
		};
		impl.vk.cmdPipelineBarrier(
			impl.cmdBuffer,
			VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			0, 0, nullptr, 0, nullptr, 2, postBarriers);

		if (impl.vk.endCommandBuffer(impl.cmdBuffer) != VK_SUCCESS) return false;

		const std::uint64_t waitValue = a_serial;
		const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		const VkTimelineSemaphoreSubmitInfo timelineInfo{
			.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
			.pNext = nullptr,
			.waitSemaphoreValueCount = 1,
			.pWaitSemaphoreValues = &waitValue,
			.signalSemaphoreValueCount = 0,
			.pSignalSemaphoreValues = nullptr,
		};
		const VkSubmitInfo submitInfo{
			.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
			.pNext = &timelineInfo,
			.waitSemaphoreCount = 1,
			.pWaitSemaphores = &impl.produceSemaphore,
			.pWaitDstStageMask = &waitStage,
			.commandBufferCount = 1,
			.pCommandBuffers = &impl.cmdBuffer,
			.signalSemaphoreCount = 0,
			.pSignalSemaphores = nullptr,
		};

		impl.interopDevice->LockSubmissionQueue();
		const VkResult submitRes = impl.vk.queueSubmit(impl.vkQueue, 1, &submitInfo, impl.copyFence);
		impl.interopDevice->ReleaseSubmissionQueue();
		if (submitRes != VK_SUCCESS) {
			REX::WARN("DxvkVulkanImporter: vkQueueSubmit failed ({})", submitRes);
			return false;
		}
		impl.copySubmitted = true;
		impl.copiedSerial = a_serial;
		return true;
	}

	ID3D11ShaderResourceView* DxvkVulkanImporter::DestinationSrv() const noexcept
	{
		return m_impl->dstSrv;
	}

	std::uint64_t DxvkVulkanImporter::ProducedSerial() const noexcept
	{
		auto& impl = *m_impl;
		if (!impl.vkDevice || impl.produceSemaphore == kNullHandle || !impl.vk.getSemaphoreCounterValue) {
			return 0;
		}
		std::uint64_t value = 0;
		if (impl.vk.getSemaphoreCounterValue(impl.vkDevice, impl.produceSemaphore, &value) != VK_SUCCESS) {
			return UINT64_MAX;
		}
		return value;
	}

	bool DxvkVulkanImporter::IsReady() const noexcept
	{
		return m_impl->slotCount > 0 && m_impl->dstSrv != nullptr && m_impl->produceSemaphore != kNullHandle;
	}

	void DxvkVulkanImporter::Release()
	{
		if (m_impl->interopDevice) m_impl->Release();
	}
}
