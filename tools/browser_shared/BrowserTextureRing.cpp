#include "BrowserTextureRing.h"

#include <cstddef>
#include <cstring>
#include <dxgi1_2.h>
#include <limits>

namespace osfui::browser
{
	void TextureRing::Attach(Microsoft::WRL::ComPtr<ID3D11Device5> a_device,
		Microsoft::WRL::ComPtr<ID3D11DeviceContext4> a_context, HANDLE a_game, LUID a_adapter, Send a_send,
		Transport a_transport)
	{
		Detach();
		m_device = std::move(a_device);
		m_context = std::move(a_context);
		m_game = a_game;
		m_adapter = a_adapter;
		m_send = std::move(a_send);
		m_transport = a_transport;
	}

	void TextureRing::Detach()
	{
		Release();
		m_fence.Reset();
		m_context.Reset();
		m_device.Reset();
		m_send = nullptr;
		m_transport = Transport::SharedGpu;
	}

	void TextureRing::Release()
	{
		for (std::uint32_t slot = 0; slot < kRingSlots; ++slot) {
			if (m_handles[slot]) ::CloseHandle(m_handles[slot]);
			m_handles[slot] = nullptr;
			m_textures[slot].Reset();
		}
		m_staging.Reset();
		if (m_sharedMemoryView) {
			::UnmapViewOfFile(m_sharedMemoryView);
			m_sharedMemoryView = nullptr;
		}
		if (m_sharedMemory) {
			::CloseHandle(m_sharedMemory);
			m_sharedMemory = nullptr;
		}
		m_rowPitch = 0;
		m_slotBytes = 0;
		m_slots.Reset();
		m_width = m_height = 0;
	}

	std::optional<TextureRing::Error> TextureRing::SwitchToSharedMemory()
	{
		if (m_transport == Transport::SharedMemory) return {};
		// A static page may never paint again. Keep its last frame and original
		// presentation metadata across the switch, even with all GPU slots held.
		Microsoft::WRL::ComPtr<ID3D11Texture2D> latest = Latest();
		const auto width = m_width, height = m_height;
		Release();
		m_fence.Reset();
		m_transport = Transport::SharedMemory;
		if (!width || !height) return {};
		if (auto error = Ensure(width, height)) return error;
		if (!latest) return {};
		const auto slot = Acquire();
		if (!slot) return Error{ E_UNEXPECTED, "acquire replacement frame" };
		m_context->CopyResource(Texture(*slot), latest.Get());
		return Publish(*slot, m_latestEpoch, m_latestComplete);
	}

	std::optional<TextureRing::Error> TextureRing::Ensure(std::uint32_t a_width, std::uint32_t a_height)
	{
		if (m_textures[0] && m_width == a_width && m_height == a_height) return std::nullopt;
		Release();
		if (!a_width || !a_height || a_width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
			a_height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
			return Error{ E_INVALIDARG, "invalid shared texture ring dimensions" };
		std::optional<Error> error;
		try { error = Build(a_width, a_height); }
		catch (...) { Release(); throw; }
		if (error) Release();
		return error;
	}

	std::optional<TextureRing::Error> TextureRing::Build(std::uint32_t a_width, std::uint32_t a_height)
	{
		return m_transport == Transport::SharedMemory
			? BuildSharedMemory(a_width, a_height)
			: BuildSharedGpu(a_width, a_height);
	}

	std::optional<TextureRing::Error> TextureRing::BuildSharedGpu(std::uint32_t a_width, std::uint32_t a_height)
	{
		if (!m_fence) {
			if (const auto hr = m_device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m_fence)); FAILED(hr))
				return Error{ hr, "create shared produce fence" };
		}
		const auto duplicate = [this](HANDLE a_local, HANDLE& a_remote) {
			return ::DuplicateHandle(::GetCurrentProcess(), a_local, m_game, &a_remote, 0, FALSE, DUPLICATE_SAME_ACCESS) != FALSE;
		};

		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = a_width;
		desc.Height = a_height;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

		// Owns the game-side duplicates until the writer delivers the announcement.
		auto remote = std::make_unique<PipeWriter::HandleBatch>(m_game, kRingSlots + 1);
		msg::Textures message{ .width = a_width, .height = a_height,
			.adapterLuidLow = m_adapter.LowPart, .adapterLuidHigh = static_cast<std::uint32_t>(m_adapter.HighPart) };
		message.slots.reserve(kRingSlots);
		for (std::uint32_t slot = 0; slot < kRingSlots; ++slot) {
			if (const auto hr = m_device->CreateTexture2D(&desc, nullptr, &m_textures[slot]); FAILED(hr))
				return Error{ hr, "create shared ring texture" };
			Microsoft::WRL::ComPtr<IDXGIResource1> resource;
			if (const auto hr = m_textures[slot].As(&resource); FAILED(hr))
				return Error{ hr, "query IDXGIResource1 for a ring texture" };
			if (const auto hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
					nullptr, &m_handles[slot]); FAILED(hr))
				return Error{ hr, "share ring texture" };
			HANDLE remoteSlot{};
			if (!duplicate(m_handles[slot], remoteSlot))
				return Error{ HRESULT_FROM_WIN32(::GetLastError()), "duplicate ring texture into game" };
			remote->Add(remoteSlot);
			message.slots.push_back(reinterpret_cast<std::uint64_t>(remoteSlot));
		}

		HANDLE localFence{};
		if (const auto hr = m_fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &localFence); FAILED(hr))
			return Error{ hr, "share produce fence" };
		HANDLE remoteFence{};
		const bool duplicated = duplicate(localFence, remoteFence);
		const auto duplicateError = ::GetLastError();
		::CloseHandle(localFence);
		if (!duplicated) return Error{ HRESULT_FROM_WIN32(duplicateError), "duplicate produce fence into game" };
		remote->Add(remoteFence);
		message.produceFence = reinterpret_cast<std::uint64_t>(remoteFence);

		m_width = a_width;
		m_height = a_height;
		// Queued ahead of every Frame that references this ring.
		if (!m_send(OSFUI::Json::Dump(msg::ToJson(message)), std::move(remote))) return Error{ E_FAIL, "send shared texture ring", true };
		return std::nullopt;
	}

	std::optional<TextureRing::Error> TextureRing::BuildSharedMemory(std::uint32_t a_width, std::uint32_t a_height)
	{
		// Align rows to D3D12's 256-byte pitch alignment and slots to 512 bytes for direct upload copies.
		constexpr std::uint64_t kRowAlignment = 256u;
		constexpr std::uint64_t kSlotAlignment = 512u;
		const std::uint64_t unalignedRow = static_cast<std::uint64_t>(a_width) * 4u;
		const std::uint64_t alignedRow = (unalignedRow + (kRowAlignment - 1u)) & ~(kRowAlignment - 1u);
		if (alignedRow == 0 || alignedRow > (std::numeric_limits<std::uint32_t>::max)())
			return Error{ E_INVALIDARG, "invalid shared-memory row pitch" };
		const auto rowPitch = static_cast<std::uint32_t>(alignedRow);
		const std::uint64_t rawSlotBytes = alignedRow * a_height;
		const std::uint64_t slotBytes = (rawSlotBytes + (kSlotAlignment - 1u)) & ~(kSlotAlignment - 1u);
		if (slotBytes < rawSlotBytes || slotBytes == 0 || slotBytes > (std::numeric_limits<std::uint64_t>::max)() / kRingSlots)
			return Error{ E_INVALIDARG, "invalid shared-memory slot size" };
		const std::uint64_t totalBytes = slotBytes * kRingSlots;
		if (totalBytes > (std::numeric_limits<std::size_t>::max)())
			return Error{ E_INVALIDARG, "shared-memory frame ring exceeds address space" };

		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = a_width;
		desc.Height = a_height;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		for (std::uint32_t slot = 0; slot < kRingSlots; ++slot) {
			if (const auto hr = m_device->CreateTexture2D(&desc, nullptr, &m_textures[slot]); FAILED(hr))
				return Error{ hr, "create local ring texture" };
		}

		D3D11_TEXTURE2D_DESC stagingDesc = desc;
		stagingDesc.Usage = D3D11_USAGE_STAGING;
		stagingDesc.BindFlags = 0;
		stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (const auto hr = m_device->CreateTexture2D(&stagingDesc, nullptr, &m_staging); FAILED(hr))
			return Error{ hr, "create staging readback texture" };

		m_sharedMemory = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
			static_cast<DWORD>(totalBytes >> 32), static_cast<DWORD>(totalBytes & 0xFFFFFFFFull), nullptr);
		if (!m_sharedMemory)
			return Error{ HRESULT_FROM_WIN32(::GetLastError()), "create shared-memory frame ring" };
		m_sharedMemoryView = ::MapViewOfFile(m_sharedMemory, FILE_MAP_WRITE, 0, 0, static_cast<SIZE_T>(totalBytes));
		if (!m_sharedMemoryView)
			return Error{ HRESULT_FROM_WIN32(::GetLastError()), "map shared-memory frame ring" };

		HANDLE remoteSection{};
		if (!::DuplicateHandle(::GetCurrentProcess(), m_sharedMemory, m_game, &remoteSection, FILE_MAP_READ, FALSE, 0))
			return Error{ HRESULT_FROM_WIN32(::GetLastError()), "duplicate shared-memory frame ring into game" };
		auto remote = std::make_unique<PipeWriter::HandleBatch>(m_game, 1);
		remote->Add(remoteSection);

		msg::Textures message{
			.width = a_width,
			.height = a_height,
			.adapterLuidLow = m_adapter.LowPart,
			.adapterLuidHigh = static_cast<std::uint32_t>(m_adapter.HighPart),
			.sharedMemory = reinterpret_cast<std::uint64_t>(remoteSection),
			.slotCount = kRingSlots,
			.rowPitch = rowPitch,
			.slotBytes = slotBytes,
		};

		m_width = a_width;
		m_height = a_height;
		m_rowPitch = rowPitch;
		m_slotBytes = slotBytes;
		if (!m_send(OSFUI::Json::Dump(msg::ToJson(message)), std::move(remote)))
			return Error{ E_FAIL, "send shared-memory frame ring", true };
		return std::nullopt;
	}

	std::optional<TextureRing::Error> TextureRing::Publish(std::uint32_t a_slot, std::uint64_t a_presentationEpoch, bool a_complete)
	{
		if (a_slot >= kRingSlots || !m_textures[a_slot])
			return Error{ E_INVALIDARG, "publish invalid ring slot" };
		const auto serial = m_slots.NextSerial();
		if (m_transport == Transport::SharedMemory) {
			if (!m_staging || !m_sharedMemoryView)
				return Error{ E_UNEXPECTED, "shared-memory frame ring not initialized" };
			m_context->CopyResource(m_staging.Get(), m_textures[a_slot].Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (const auto hr = m_context->Map(m_staging.Get(), 0, D3D11_MAP_READ, 0, &mapped); FAILED(hr))
				return Error{ hr, "map staging frame texture" };
			const auto copyRowBytes = static_cast<std::size_t>(m_width) * 4u;
			if (!mapped.pData || mapped.RowPitch < copyRowBytes) {
				m_context->Unmap(m_staging.Get(), 0);
				return Error{ E_FAIL, "invalid mapped staging texture layout" };
			}
			auto* dst = static_cast<std::byte*>(m_sharedMemoryView) +
				static_cast<std::size_t>(a_slot) * static_cast<std::size_t>(m_slotBytes);
			const auto* src = static_cast<const std::byte*>(mapped.pData);
			if (mapped.RowPitch == m_rowPitch) {
				// Staging textures only guarantee valid bytes through the last row's pixels, not trailing row padding.
				const auto totalCopyBytes = static_cast<std::size_t>(m_height - 1u) * m_rowPitch + copyRowBytes;
				std::memcpy(dst, src, totalCopyBytes);
			} else {
				for (std::uint32_t y = 0; y < m_height; ++y) {
					std::memcpy(dst + static_cast<std::size_t>(y) * m_rowPitch,
						src + static_cast<std::size_t>(y) * mapped.RowPitch, copyRowBytes);
				}
			}
			m_context->Unmap(m_staging.Get(), 0);
		} else {
			if (const auto hr = m_context->Signal(m_fence.Get(), serial); FAILED(hr))
				return Error{ hr, "signal shared frame fence" };
			m_context->Flush();
		}
		m_slots.Published(a_slot, serial);
		m_latestEpoch = a_presentationEpoch;
		m_latestComplete = a_complete;
		if (!m_send(msg::Encode(msg::Frame{ .slot = a_slot, .serial = serial, .width = m_width, .height = m_height,
				.presentationEpoch = a_presentationEpoch, .complete = a_complete }), nullptr))
			return Error{ E_FAIL, "send frame", true };
		return std::nullopt;
	}
}
