#pragma once

// Self-contained DXVK COM interop interfaces (matching doitsujin/dxvk src/dxgi/dxgi_interfaces.h)
// and Khronos Vulkan 1.2 + Win32 external memory/semaphore ABI declarations.
// Requires no external Vulkan SDK at build time and no hard link to vulkan-1.dll at runtime.

#include <cstdint>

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

#ifndef VKAPI_PTR
#	define VKAPI_PTR __stdcall
#endif

namespace OSFUI::Vk
{
	using VkFlags = std::uint32_t;
	using VkBool32 = std::uint32_t;
	using VkDeviceSize = std::uint64_t;
	using VkResult = std::int32_t;
	using VkStructureType = std::int32_t;
	using VkFormat = std::int32_t;
	using VkImageType = std::int32_t;
	using VkImageTiling = std::int32_t;
	using VkImageLayout = std::int32_t;
	using VkSharingMode = std::int32_t;
	using VkCommandBufferLevel = std::int32_t;
	using VkSemaphoreType = std::int32_t;
	using VkSampleCountFlagBits = std::uint32_t;
	using VkImageCreateFlags = VkFlags;
	using VkImageUsageFlags = VkFlags;
	using VkImageAspectFlags = VkFlags;
	using VkAccessFlags = VkFlags;
	using VkPipelineStageFlags = VkFlags;
	using VkCommandPoolCreateFlags = VkFlags;
	using VkCommandBufferUsageFlags = VkFlags;
	using VkFenceCreateFlags = VkFlags;
	using VkSemaphoreCreateFlags = VkFlags;
	using VkSemaphoreImportFlags = VkFlags;
	using VkExternalMemoryHandleTypeFlags = VkFlags;
	using VkExternalMemoryHandleTypeFlagBits = VkFlags;
	using VkExternalSemaphoreHandleTypeFlagBits = VkFlags;
	using VkDependencyFlags = VkFlags;
	using VkMemoryPropertyFlags = VkFlags;

	// Dispatchable handles (pointers on x64).
	struct VkInstance_T;
	struct VkPhysicalDevice_T;
	struct VkDevice_T;
	struct VkQueue_T;
	struct VkCommandBuffer_T;
	using VkInstance = VkInstance_T*;
	using VkPhysicalDevice = VkPhysicalDevice_T*;
	using VkDevice = VkDevice_T*;
	using VkQueue = VkQueue_T*;
	using VkCommandBuffer = VkCommandBuffer_T*;

	// Non-dispatchable handles (64-bit integers on x64).
	using VkImage = std::uint64_t;
	using VkBuffer = std::uint64_t;
	using VkDeviceMemory = std::uint64_t;
	using VkSemaphore = std::uint64_t;
	using VkFence = std::uint64_t;
	using VkCommandPool = std::uint64_t;

	inline constexpr std::uint64_t kNullHandle = 0;

	// Verified verbatim against KhronosGroup/Vulkan-Headers vulkan_core.h & vulkan_win32.h.
	inline constexpr VkResult VK_SUCCESS = 0;
	inline constexpr VkResult VK_NOT_READY = 1;
	inline constexpr VkResult VK_TIMEOUT = 2;
	inline constexpr VkResult VK_ERROR_DEVICE_LOST = -4;

	// Device loss counts as completion for object lifetime. A timeout does not.
	constexpr bool CopyResourcesIdle(VkResult a_wait)
	{
		return a_wait == VK_SUCCESS || a_wait == VK_ERROR_DEVICE_LOST;
	}

	inline constexpr VkStructureType VK_STRUCTURE_TYPE_SUBMIT_INFO = 4;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = 5;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_FENCE_CREATE_INFO = 8;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO = 9;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO = 14;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO = 39;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO = 40;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO = 42;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER = 45;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO = 1000072001;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO = 1000127001;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR = 1000073000;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR = 1000073002;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR = 1000078000;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO = 1000207002;
	inline constexpr VkStructureType VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO = 1000207003;

	inline constexpr VkFormat VK_FORMAT_B8G8R8A8_UNORM = 44;
	inline constexpr VkImageType VK_IMAGE_TYPE_2D = 1;
	inline constexpr VkImageTiling VK_IMAGE_TILING_OPTIMAL = 0;
	inline constexpr VkSharingMode VK_SHARING_MODE_EXCLUSIVE = 0;
	inline constexpr VkSampleCountFlagBits VK_SAMPLE_COUNT_1_BIT = 1;
	inline constexpr VkImageUsageFlags VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 0x00000001;
	inline constexpr VkImageUsageFlags VK_IMAGE_USAGE_SAMPLED_BIT = 0x00000004;
	inline constexpr VkImageUsageFlags VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT = 0x00000010;
	inline constexpr VkImageAspectFlags VK_IMAGE_ASPECT_COLOR_BIT = 0x00000001;

	inline constexpr VkImageLayout VK_IMAGE_LAYOUT_UNDEFINED = 0;
	inline constexpr VkImageLayout VK_IMAGE_LAYOUT_GENERAL = 1;
	inline constexpr VkImageLayout VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL = 5;
	inline constexpr VkImageLayout VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 6;
	inline constexpr VkImageLayout VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7;

	inline constexpr VkAccessFlags VK_ACCESS_TRANSFER_READ_BIT = 0x00000800;
	inline constexpr VkAccessFlags VK_ACCESS_TRANSFER_WRITE_BIT = 0x00001000;
	inline constexpr VkAccessFlags VK_ACCESS_SHADER_READ_BIT = 0x00000020;
	inline constexpr VkAccessFlags VK_ACCESS_MEMORY_READ_BIT = 0x00008000;
	inline constexpr VkAccessFlags VK_ACCESS_MEMORY_WRITE_BIT = 0x00010000;

	inline constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT = 0x00000001;
	inline constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT = 0x00000080;
	inline constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_TRANSFER_BIT = 0x00001000;
	inline constexpr VkPipelineStageFlags VK_PIPELINE_STAGE_ALL_COMMANDS_BIT = 0x00010000;

	inline constexpr VkCommandPoolCreateFlags VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT = 0x00000002;
	inline constexpr VkCommandBufferLevel VK_COMMAND_BUFFER_LEVEL_PRIMARY = 0;
	inline constexpr VkCommandBufferUsageFlags VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT = 0x00000001;
	inline constexpr VkFenceCreateFlags VK_FENCE_CREATE_SIGNALED_BIT = 0x00000001;
	inline constexpr VkSemaphoreType VK_SEMAPHORE_TYPE_TIMELINE = 1;

	inline constexpr VkExternalMemoryHandleTypeFlagBits VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT = 0x00000008;
	inline constexpr VkExternalSemaphoreHandleTypeFlagBits VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT = 0x00000008;
	inline constexpr std::uint32_t VK_QUEUE_FAMILY_EXTERNAL = ~1u;
	inline constexpr std::uint32_t VK_QUEUE_FAMILY_IGNORED = ~0u;
	inline constexpr std::uint32_t VK_REMAINING_MIP_LEVELS = ~0u;
	inline constexpr std::uint32_t VK_REMAINING_ARRAY_LAYERS = ~0u;

	struct VkExtent3D
	{
		std::uint32_t width;
		std::uint32_t height;
		std::uint32_t depth;
	};

	struct VkOffset3D
	{
		std::int32_t x;
		std::int32_t y;
		std::int32_t z;
	};

	struct VkImageSubresourceRange
	{
		VkImageAspectFlags aspectMask;
		std::uint32_t      baseMipLevel;
		std::uint32_t      levelCount;
		std::uint32_t      baseArrayLayer;
		std::uint32_t      layerCount;
	};

	struct VkImageSubresourceLayers
	{
		VkImageAspectFlags aspectMask;
		std::uint32_t      mipLevel;
		std::uint32_t      baseArrayLayer;
		std::uint32_t      layerCount;
	};

	struct VkImageCreateInfo
	{
		VkStructureType       sType;
		const void*           pNext;
		VkImageCreateFlags    flags;
		VkImageType           imageType;
		VkFormat              format;
		VkExtent3D            extent;
		std::uint32_t         mipLevels;
		std::uint32_t         arrayLayers;
		VkSampleCountFlagBits samples;
		VkImageTiling         tiling;
		VkImageUsageFlags     usage;
		VkSharingMode         sharingMode;
		std::uint32_t         queueFamilyIndexCount;
		const std::uint32_t*  pQueueFamilyIndices;
		VkImageLayout         initialLayout;
	};

	struct VkExternalMemoryImageCreateInfo
	{
		VkStructureType                 sType;
		const void*                     pNext;
		VkExternalMemoryHandleTypeFlags handleTypes;
	};

	struct VkMemoryRequirements
	{
		VkDeviceSize  size;
		VkDeviceSize  alignment;
		std::uint32_t memoryTypeBits;
	};

	struct VkMemoryAllocateInfo
	{
		VkStructureType sType;
		const void*     pNext;
		VkDeviceSize    allocationSize;
		std::uint32_t   memoryTypeIndex;
	};

	struct VkMemoryDedicatedAllocateInfo
	{
		VkStructureType sType;
		const void*     pNext;
		VkImage         image;
		VkBuffer        buffer;
	};

	struct VkImportMemoryWin32HandleInfoKHR
	{
		VkStructureType                    sType;
		const void*                        pNext;
		VkExternalMemoryHandleTypeFlagBits handleType;
		HANDLE                             handle;
		LPCWSTR                            name;
	};

	struct VkMemoryWin32HandlePropertiesKHR
	{
		VkStructureType sType;
		void*           pNext;
		std::uint32_t   memoryTypeBits;
	};

	struct VkSemaphoreCreateInfo
	{
		VkStructureType        sType;
		const void*            pNext;
		VkSemaphoreCreateFlags flags;
	};

	struct VkSemaphoreTypeCreateInfo
	{
		VkStructureType sType;
		const void*     pNext;
		VkSemaphoreType semaphoreType;
		std::uint64_t   initialValue;
	};

	struct VkImportSemaphoreWin32HandleInfoKHR
	{
		VkStructureType                       sType;
		const void*                           pNext;
		VkSemaphore                           semaphore;
		VkSemaphoreImportFlags                flags;
		VkExternalSemaphoreHandleTypeFlagBits handleType;
		HANDLE                                handle;
		LPCWSTR                               name;
	};

	struct VkTimelineSemaphoreSubmitInfo
	{
		VkStructureType     sType;
		const void*         pNext;
		std::uint32_t       waitSemaphoreValueCount;
		const std::uint64_t* pWaitSemaphoreValues;
		std::uint32_t       signalSemaphoreValueCount;
		const std::uint64_t* pSignalSemaphoreValues;
	};

	struct VkSubmitInfo
	{
		VkStructureType             sType;
		const void*                 pNext;
		std::uint32_t               waitSemaphoreCount;
		const VkSemaphore*          pWaitSemaphores;
		const VkPipelineStageFlags* pWaitDstStageMask;
		std::uint32_t               commandBufferCount;
		const VkCommandBuffer*      pCommandBuffers;
		std::uint32_t               signalSemaphoreCount;
		const VkSemaphore*          pSignalSemaphores;
	};

	struct VkFenceCreateInfo
	{
		VkStructureType    sType;
		const void*        pNext;
		VkFenceCreateFlags flags;
	};

	struct VkCommandPoolCreateInfo
	{
		VkStructureType          sType;
		const void*              pNext;
		VkCommandPoolCreateFlags flags;
		std::uint32_t            queueFamilyIndex;
	};

	struct VkCommandBufferAllocateInfo
	{
		VkStructureType      sType;
		const void*          pNext;
		VkCommandPool        commandPool;
		VkCommandBufferLevel level;
		std::uint32_t        commandBufferCount;
	};

	struct VkCommandBufferBeginInfo
	{
		VkStructureType           sType;
		const void*               pNext;
		VkCommandBufferUsageFlags flags;
		const void*               pInheritanceInfo;
	};

	struct VkImageMemoryBarrier
	{
		VkStructureType         sType;
		const void*             pNext;
		VkAccessFlags           srcAccessMask;
		VkAccessFlags           dstAccessMask;
		VkImageLayout           oldLayout;
		VkImageLayout           newLayout;
		std::uint32_t           srcQueueFamilyIndex;
		std::uint32_t           dstQueueFamilyIndex;
		VkImage                 image;
		VkImageSubresourceRange subresourceRange;
	};

	// The exclusive D3D11 texture crosses the external boundary in GENERAL.
	constexpr VkImageMemoryBarrier ExternalCopyBarrier(VkImage a_image, std::uint32_t a_family, bool a_acquire)
	{
		return {
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.srcAccessMask = a_acquire ? 0u : VK_ACCESS_TRANSFER_READ_BIT,
			.dstAccessMask = a_acquire ? VK_ACCESS_TRANSFER_READ_BIT : 0u,
			.oldLayout = a_acquire ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			.newLayout = a_acquire ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
			.srcQueueFamilyIndex = a_acquire ? VK_QUEUE_FAMILY_EXTERNAL : a_family,
			.dstQueueFamilyIndex = a_acquire ? a_family : VK_QUEUE_FAMILY_EXTERNAL,
			.image = a_image,
			.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
		};
	}

	struct VkImageCopy
	{
		VkImageSubresourceLayers srcSubresource;
		VkOffset3D               srcOffset;
		VkImageSubresourceLayers dstSubresource;
		VkOffset3D               dstOffset;
		VkExtent3D               extent;
	};

	struct VkAllocationCallbacks;

	using PFN_vkVoidFunction = void(VKAPI_PTR*)();
	using PFN_vkGetInstanceProcAddr = PFN_vkVoidFunction(VKAPI_PTR*)(VkInstance, const char*);
	using PFN_vkGetDeviceProcAddr = PFN_vkVoidFunction(VKAPI_PTR*)(VkDevice, const char*);

	using PFN_vkCreateImage = VkResult(VKAPI_PTR*)(VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage*);
	using PFN_vkDestroyImage = void(VKAPI_PTR*)(VkDevice, VkImage, const VkAllocationCallbacks*);
	using PFN_vkGetImageMemoryRequirements = void(VKAPI_PTR*)(VkDevice, VkImage, VkMemoryRequirements*);
	using PFN_vkAllocateMemory = VkResult(VKAPI_PTR*)(VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory*);
	using PFN_vkFreeMemory = void(VKAPI_PTR*)(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*);
	using PFN_vkBindImageMemory = VkResult(VKAPI_PTR*)(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize);
	using PFN_vkGetMemoryWin32HandlePropertiesKHR = VkResult(VKAPI_PTR*)(VkDevice, VkExternalMemoryHandleTypeFlagBits, HANDLE, VkMemoryWin32HandlePropertiesKHR*);

	using PFN_vkCreateSemaphore = VkResult(VKAPI_PTR*)(VkDevice, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore*);
	using PFN_vkDestroySemaphore = void(VKAPI_PTR*)(VkDevice, VkSemaphore, const VkAllocationCallbacks*);
	using PFN_vkImportSemaphoreWin32HandleKHR = VkResult(VKAPI_PTR*)(VkDevice, const VkImportSemaphoreWin32HandleInfoKHR*);
	using PFN_vkGetSemaphoreCounterValue = VkResult(VKAPI_PTR*)(VkDevice, VkSemaphore, std::uint64_t*);

	using PFN_vkCreateFence = VkResult(VKAPI_PTR*)(VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*, VkFence*);
	using PFN_vkDestroyFence = void(VKAPI_PTR*)(VkDevice, VkFence, const VkAllocationCallbacks*);
	using PFN_vkWaitForFences = VkResult(VKAPI_PTR*)(VkDevice, std::uint32_t, const VkFence*, VkBool32, std::uint64_t);
	using PFN_vkResetFences = VkResult(VKAPI_PTR*)(VkDevice, std::uint32_t, const VkFence*);

	using PFN_vkCreateCommandPool = VkResult(VKAPI_PTR*)(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool*);
	using PFN_vkDestroyCommandPool = void(VKAPI_PTR*)(VkDevice, VkCommandPool, const VkAllocationCallbacks*);
	using PFN_vkAllocateCommandBuffers = VkResult(VKAPI_PTR*)(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*);
	using PFN_vkResetCommandBuffer = VkResult(VKAPI_PTR*)(VkCommandBuffer, VkFlags);
	using PFN_vkBeginCommandBuffer = VkResult(VKAPI_PTR*)(VkCommandBuffer, const VkCommandBufferBeginInfo*);
	using PFN_vkEndCommandBuffer = VkResult(VKAPI_PTR*)(VkCommandBuffer);
	using PFN_vkCmdPipelineBarrier = void(VKAPI_PTR*)(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags,
		std::uint32_t, const void*, std::uint32_t, const void*, std::uint32_t, const VkImageMemoryBarrier*);
	using PFN_vkCmdCopyImage = void(VKAPI_PTR*)(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, std::uint32_t, const VkImageCopy*);
	using PFN_vkQueueSubmit = VkResult(VKAPI_PTR*)(VkQueue, std::uint32_t, const VkSubmitInfo*, VkFence);

	// Minimal subset of DXVK COM interop interfaces (matching doitsujin/dxvk src/dxgi/dxgi_interfaces.h).
	struct IDXGIVkInteropDevice;

	MIDL_INTERFACE("5546cf8c-77e7-4341-b05d-8d4d5000e77d")
	IDXGIVkInteropSurface : public IUnknown
	{
		virtual HRESULT STDMETHODCALLTYPE GetDevice(IDXGIVkInteropDevice** ppDevice) = 0;
		virtual HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(
			VkImage*           pHandle,
			VkImageLayout*     pLayout,
			VkImageCreateInfo* pInfo) = 0;
	};

	MIDL_INTERFACE("e2ef5fa5-dc21-4af7-90c4-f67ef6a09323")
	IDXGIVkInteropDevice : public IUnknown
	{
		virtual void STDMETHODCALLTYPE GetVulkanHandles(
			VkInstance*       pInstance,
			VkPhysicalDevice* pPhysDev,
			VkDevice*         pDevice) = 0;
		virtual void STDMETHODCALLTYPE GetSubmissionQueue(
			VkQueue*       pQueue,
			std::uint32_t* pQueueFamilyIndex) = 0;
		virtual void STDMETHODCALLTYPE TransitionSurfaceLayout(
			IDXGIVkInteropSurface*       pSurface,
			const VkImageSubresourceRange* pSubresources,
			VkImageLayout                OldLayout,
			VkImageLayout                NewLayout) = 0;
		virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
		virtual void STDMETHODCALLTYPE LockSubmissionQueue() = 0;
		virtual void STDMETHODCALLTYPE ReleaseSubmissionQueue() = 0;
	};

	MIDL_INTERFACE("4c5e1b0d-b0c8-4131-bfd8-9b2476f7f408")
	IDXGIVkInteropFactory : public IUnknown
	{
		virtual void STDMETHODCALLTYPE GetVulkanInstance(
			VkInstance*                pInstance,
			PFN_vkGetInstanceProcAddr* ppfnVkGetInstanceProcAddr) = 0;
	};

	[[nodiscard]] inline std::uint32_t SelectMemoryTypeIndex(std::uint32_t a_imageTypeBits, std::uint32_t a_handleTypeBits) noexcept
	{
		const std::uint32_t mask = a_imageTypeBits & a_handleTypeBits;
		if (mask == 0) return ~0u;
		unsigned long index = 0;
		if (::_BitScanForward(&index, mask)) return static_cast<std::uint32_t>(index);
		return ~0u;
	}
}
