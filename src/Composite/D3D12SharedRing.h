#pragma once

#include "D3D12Prologue.h"
#include "Render/SharedTextureTransport.h"

#include <mutex>

namespace OSFUI
{
	class SharedFrameConsumer;

	struct D3D12SharedRing
	{
		std::mutex drawMutex;
		ID3D12Resource* slots[SharedRingDesc::kMaxSlots]{};
		ID3D12Resource* uploads[SharedRingDesc::kMaxSlots]{};
		void* uploadMapped[SharedRingDesc::kMaxSlots]{};
		std::uint64_t uploadedSerial[SharedRingDesc::kMaxSlots]{};
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT uploadFootprint{};
		const std::byte* sharedMemoryView{ nullptr };
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };
		std::uint32_t rowPitch{ 0 };
		std::uint64_t slotBytes{ 0 };
		ID3D12Fence* produceFence{ nullptr };
		std::uint32_t slotCount{ 0 };
		std::uint64_t activeGeneration{ 0 };

		[[nodiscard]] bool IsSharedMemory() const noexcept { return sharedMemoryView != nullptr; }
		[[nodiscard]] bool IsReady() const noexcept { return slotCount > 0 && (produceFence != nullptr || sharedMemoryView != nullptr); }

		void Release();
		void AdoptPending(SharedFrameConsumer& a_frames, ID3D12Device* a_device,
			ID3D12DescriptorHeap* a_heap, std::uint32_t a_stride);
		bool RevealFrameReady(const SharedFrameConsumer& a_frames, std::uint32_t a_width, std::uint32_t a_height);
	};
}
