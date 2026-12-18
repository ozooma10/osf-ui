#pragma once

#include <d3d11_4.h>
#include <wrl/client.h>

#include <cstdint>
#include <deque>
#include <utility>

namespace OSFUI::Skyrim
{
	inline bool IsGamePresent(const IDXGISwapChain* a_game, const IDXGISwapChain* a_present, UINT a_flags)
	{
		return a_game && a_game == a_present && !(a_flags & DXGI_PRESENT_TEST);
	}

	enum class QueryStatus { Pending, Completed, Failed };
	constexpr QueryStatus RetirementStatus(HRESULT a_result, BOOL a_done)
	{
		if (FAILED(a_result)) return QueryStatus::Failed;
		return a_result == S_OK && a_done ? QueryStatus::Completed : QueryStatus::Pending;
	}

	// Values name reads on one immediate context. A completed event also covers
	// every earlier fence-backed read, including a submission whose signal failed.
	class ReadRetirement
	{
	public:
		void Initialize(ID3D11Device5* a_device, ID3D11DeviceContext4* a_context)
		{
			if (a_device && a_context) {
				(void)a_device->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(m_fence.GetAddressOf()));
			}
		}

		bool UsesFence() const { return m_fence.Get() != nullptr; }

		void Submit(ID3D11Device* a_device, ID3D11DeviceContext* a_context, std::uint64_t a_value, auto a_signal)
		{
			m_latest = a_value;
			if (m_fence) {
				if (SUCCEEDED(a_signal(m_fence.Get(), a_value))) return;
				m_fence.Reset();
			}
			QueueEvent(a_device, a_context);
		}

		std::uint64_t Poll(ID3D11Device* a_device, ID3D11DeviceContext* a_context)
		{
			if (m_fence) {
				const auto value = m_fence->GetCompletedValue();
				if (value != UINT64_MAX) m_completed = value;
			}
			while (!m_events.empty()) {
				auto& front = m_events.front();
				BOOL done = FALSE;
				const auto hr = a_context->GetData(front.query.Get(), &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH);
				const auto status = RetirementStatus(hr, done);
				if (status == QueryStatus::Pending) break;
				if (status == QueryStatus::Completed) m_completed = front.value;
				m_events.pop_front();
			}
			// Allocation or GetData failed. Retry even while hidden, without
			// acknowledging a read until the replacement marker completes.
			if (!m_fence && m_events.empty() && m_latest > m_completed) {
				QueueEvent(a_device, a_context);
				if (!m_events.empty()) a_context->Flush();
			}
			return m_completed;
		}

	private:
		void QueueEvent(ID3D11Device* a_device, ID3D11DeviceContext* a_context)
		{
			const D3D11_QUERY_DESC desc{ D3D11_QUERY_EVENT, 0 };
			Microsoft::WRL::ComPtr<ID3D11Query> query;
			if (FAILED(a_device->CreateQuery(&desc, &query)) || !query) return;
			a_context->End(query.Get());
			m_events.push_back({ m_latest, std::move(query) });
		}

		struct Event
		{
			std::uint64_t value;
			Microsoft::WRL::ComPtr<ID3D11Query> query;
		};
		Microsoft::WRL::ComPtr<ID3D11Fence> m_fence;
		std::deque<Event> m_events;
		std::uint64_t m_latest{}, m_completed{};
	};
}
