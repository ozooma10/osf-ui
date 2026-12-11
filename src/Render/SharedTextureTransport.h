#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace OSFUI
{
	struct FrameBufferView
	{
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };
		std::uint64_t ringGeneration{ 0 };
		std::uint64_t frameIndex{ 0 };
		std::uint32_t sharedSlot{ 0 };
	};

	struct SharedRingDesc
	{
		static constexpr std::size_t   kMaxSlots = 8;
		static constexpr std::uint32_t kMaxDimension = 16384;
		// Shared-memory frames are copied to RAM before msg::Frame is sent, so any valid
		// serial is already produced while staying below D3D12's UINT64_MAX device-lost sentinel.
		static constexpr std::uint64_t kSharedMemoryProduced = (std::numeric_limits<std::uint64_t>::max)() - 1u;

		void*         slotHandles[kMaxSlots]{};
		std::uint32_t slotCount{ 0 };
		void*         produceFence{ nullptr };
		void*         sharedMemory{ nullptr };
		std::uint32_t rowPitch{ 0 };
		std::uint64_t slotBytes{ 0 };
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };
		std::uint32_t adapterLuidLow{ 0 };
		std::uint32_t adapterLuidHigh{ 0 };
		std::uint64_t generation{ 0 };

		[[nodiscard]] bool IsSharedMemory() const noexcept { return sharedMemory != nullptr; }

		[[nodiscard]] static constexpr bool HasValidSharedMemoryLayout(
			std::uint32_t a_width, std::uint32_t a_height, std::uint32_t a_slotCount,
			std::uint32_t a_rowPitch, std::uint64_t a_slotBytes) noexcept
		{
			if (a_width == 0 || a_height == 0 || a_width > kMaxDimension || a_height > kMaxDimension) return false;
			if (a_slotCount == 0 || a_slotCount > kMaxSlots) return false;
			const std::uint64_t minRowBytes = static_cast<std::uint64_t>(a_width) * 4u;
			const std::uint64_t minSlotBytes = static_cast<std::uint64_t>(a_rowPitch) * a_height;
			return a_rowPitch >= minRowBytes && a_slotBytes >= minSlotBytes && a_slotBytes > 0 &&
				a_slotBytes <= (std::numeric_limits<std::uint64_t>::max)() / a_slotCount &&
				a_slotBytes * a_slotCount <= (std::numeric_limits<std::size_t>::max)();
		}

		[[nodiscard]] constexpr bool HasValidSharedMemoryLayout() const noexcept
		{
			return HasValidSharedMemoryLayout(width, height, slotCount, rowPitch, slotBytes);
		}
	};
}
