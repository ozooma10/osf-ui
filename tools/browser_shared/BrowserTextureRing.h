#pragma once

#include "BrowserMessages.h"
#include "BrowserPipeWriter.h"
#include "BrowserTextureRingSlots.h"

#include <Windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace osfui::browser
{
	// The host side of the shared-texture transport: kRingSlots shared NT-handle BGRA textures
	// and one shared produce fence, announced with msg::Textures and published one slot at a time
	// with msg::Frame. No keyed mutex: the game reads slots without AcquireSync, ordered by the
	// produce fence and released by FrameAck. The host only fills the slot it acquired.
	// Not thread-safe: drive it from the thread that owns the device's immediate context.
	class TextureRing
	{
	public:
		// SharedGpu uses cross-process DXGI NT handles + a shared fence (native Windows).
		// SharedMemory copies composited frames into a duplicated Win32 file mapping to avoid
		// DXVK <-> vkd3d-proton ID3D12Device::OpenSharedHandle crashes under Wine/Proton.
		enum class Transport : std::uint8_t
		{
			SharedGpu,
			SharedMemory,
		};

		// Queues without pipe I/O. The batch closes duplicated game handles unless written.
		using Send = std::function<bool(std::string, std::unique_ptr<PipeWriter::HandleBatch>)>;

		struct Error
		{
			HRESULT     code{ S_OK };
			const char* operation{ nullptr };
			bool        sendFailed{ false }; // the writer refused the message; the host's Send saw why
		};

		TextureRing() = default;
		~TextureRing() { Release(); }
		TextureRing(const TextureRing&) = delete;
		TextureRing& operator=(const TextureRing&) = delete;

		// a_game is borrowed and must outlive the ring. a_adapter is announced to the game.
		void Attach(Microsoft::WRL::ComPtr<ID3D11Device5> a_device,
			Microsoft::WRL::ComPtr<ID3D11DeviceContext4> a_context, HANDLE a_game, LUID a_adapter, Send a_send,
			Transport a_transport = Transport::SharedGpu);
		// Releases the ring, the produce fence and the device references.
		void Detach();

		[[nodiscard]] Transport TransportMode() const noexcept { return m_transport; }

		// Builds and announces a ring of this size unless the current one matches. On failure the
		// ring is released and nothing is announced.
		[[nodiscard]] std::optional<Error> Ensure(std::uint32_t a_width, std::uint32_t a_height);
		void Release();
		[[nodiscard]] std::optional<Error> SwitchToSharedMemory();

		// A slot the host may draw or copy into, or nullopt while the game holds every slot.
		[[nodiscard]] std::optional<std::uint32_t> Acquire() const
		{
			return m_textures[0] ? m_slots.Acquire() : std::nullopt;
		}
		[[nodiscard]] ID3D11Texture2D* Texture(std::uint32_t a_slot) const { return m_textures[a_slot].Get(); }
		// After the host queued its writes to an acquired slot: signal, flush and send msg::Frame.
		[[nodiscard]] std::optional<Error> Publish(std::uint32_t a_slot, std::uint64_t a_presentationEpoch, bool a_complete);
		// False for a slot outside the ring.
		bool Acknowledge(std::uint32_t a_slot, std::uint64_t a_serial) { return m_slots.Acknowledge(a_slot, a_serial); }

		[[nodiscard]] std::uint32_t Width() const { return m_width; }
		[[nodiscard]] std::uint32_t Height() const { return m_height; }
		// The last issued frame serial; zero until the first publish.
		[[nodiscard]] std::uint64_t Serial() const { return m_slots.Serial(); }
		// The last published slot of the current ring. Reading it is safe while the game holds it.
		[[nodiscard]] ID3D11Texture2D* Latest() const
		{
			const auto slot = m_slots.Latest();
			return slot ? m_textures[*slot].Get() : nullptr;
		}

	private:
		[[nodiscard]] std::optional<Error> Build(std::uint32_t a_width, std::uint32_t a_height);
		[[nodiscard]] std::optional<Error> BuildSharedGpu(std::uint32_t a_width, std::uint32_t a_height);
		[[nodiscard]] std::optional<Error> BuildSharedMemory(std::uint32_t a_width, std::uint32_t a_height);

		Microsoft::WRL::ComPtr<ID3D11Device5> m_device;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext4> m_context;
		Microsoft::WRL::ComPtr<ID3D11Fence> m_fence;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_staging;
		std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kRingSlots> m_textures;
		std::array<HANDLE, kRingSlots> m_handles{};
		HANDLE m_sharedMemory{ nullptr };
		void* m_sharedMemoryView{ nullptr };
		std::uint32_t m_rowPitch{ 0 };
		std::uint64_t m_slotBytes{ 0 };
		TextureRingSlots m_slots;
		std::uint64_t m_latestEpoch{};
		bool m_latestComplete{};
		HANDLE m_game{ nullptr };
		LUID m_adapter{};
		Send m_send;
		Transport m_transport{ Transport::SharedGpu };
		std::uint32_t m_width{ 0 }, m_height{ 0 };
	};
}
