#include "BrowserTextureRing.h"

#include <dxgi1_2.h>

namespace osfui::browser
{
	void TextureRing::Attach(Microsoft::WRL::ComPtr<ID3D11Device5> a_device,
		Microsoft::WRL::ComPtr<ID3D11DeviceContext4> a_context, HANDLE a_game, LUID a_adapter, Send a_send)
	{
		Detach();
		m_device = std::move(a_device);
		m_context = std::move(a_context);
		m_game = a_game;
		m_adapter = a_adapter;
		m_send = std::move(a_send);
	}

	void TextureRing::Detach()
	{
		Release();
		m_fence.Reset();
		m_context.Reset();
		m_device.Reset();
		m_send = nullptr;
	}

	void TextureRing::Release()
	{
		for (std::uint32_t slot = 0; slot < kRingSlots; ++slot) {
			if (m_handles[slot]) ::CloseHandle(m_handles[slot]);
			m_handles[slot] = nullptr;
			m_textures[slot].Reset();
		}
		m_slots.Reset();
		m_width = m_height = 0;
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

	std::optional<TextureRing::Error> TextureRing::Publish(std::uint32_t a_slot, std::uint64_t a_presentationEpoch, bool a_complete)
	{
		const auto serial = m_slots.NextSerial();
		if (const auto hr = m_context->Signal(m_fence.Get(), serial); FAILED(hr))
			return Error{ hr, "signal shared frame fence" };
		m_context->Flush();
		m_slots.Published(a_slot, serial);
		if (!m_send(msg::Encode(msg::Frame{ .slot = a_slot, .serial = serial, .width = m_width, .height = m_height,
				.presentationEpoch = a_presentationEpoch, .complete = a_complete }), nullptr))
			return Error{ E_FAIL, "send frame", true };
		return std::nullopt;
	}
}
