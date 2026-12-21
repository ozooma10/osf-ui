#include "Input/RelativePointerSession.h"

#include "API/BridgeApi.h"

#include <utility>

namespace OSFUI
{
	bool RelativePointerSession::Submit(Input a_input)
	{
		const auto session = m_activeSession.load(std::memory_order_acquire);
		if (!session) return false;
		std::scoped_lock lock(m_inputMutex);
		if (m_activeSession.load(std::memory_order_relaxed) != session) return false;
		m_input.dx += a_input.dx;
		m_input.dy += a_input.dy;
		m_input.wheel += a_input.wheel;
		if (a_input.stop != Stop::kNone) {
			m_input.stop = a_input.stop;
			m_activeSession.store(0, std::memory_order_release);
		}
		return true;
	}

	RelativePointerSession::Input RelativePointerSession::TakeInput(bool a_close)
	{
		std::scoped_lock lock(m_inputMutex);
		if (a_close) m_activeSession.store(0, std::memory_order_release);
		return std::exchange(m_input, {});
	}

	bool RelativePointerSession::Begin(std::string_view a_viewId)
	{
		if (m_activeSession.load(std::memory_order_acquire) && m_view == a_viewId) return true;
		if (!m_view.empty()) Finish(API::RelativePointerPhase::kCancel);
		m_view = a_viewId;
		{
			std::scoped_lock lock(m_inputMutex);
			m_activeSession.store(m_nextSession++, std::memory_order_release);
		}
		if (!API::BridgeApi::Get().DispatchRelativePointer(m_view, API::RelativePointerPhase::kBegin)) {
			TakeInput(true);
			m_view.clear();
			return false;
		}
		return true;
	}

	void RelativePointerSession::End(std::string_view a_viewId)
	{
		if (!m_view.empty() && m_view == a_viewId) Finish(API::RelativePointerPhase::kEnd);
	}

	void RelativePointerSession::Cancel(std::string_view a_viewId)
	{
		if (!m_view.empty() && (a_viewId.empty() || m_view == a_viewId)) Finish(API::RelativePointerPhase::kCancel);
	}

	void RelativePointerSession::ResetSession()
	{
		if (m_view.empty()) return;
		// A load retires the owner and any undelivered motion together. A
		// normal drag ending flushes that motion, which is unsafe here.
		TakeInput(true);
		const auto view = std::exchange(m_view, {});
		API::BridgeApi::Get().DispatchRelativePointer(view, API::RelativePointerPhase::kCancel);
	}

	bool RelativePointerSession::DispatchMotion(const Input& a_input)
	{
		return (a_input.dx == 0.0f && a_input.dy == 0.0f && a_input.wheel == 0.0f) ||
			API::BridgeApi::Get().DispatchRelativePointer(m_view, API::RelativePointerPhase::kUpdate,
				a_input.dx, a_input.dy, a_input.wheel);
	}

	void RelativePointerSession::Finish(API::RelativePointerPhase a_phase)
	{
		DispatchMotion(TakeInput(true));
		API::BridgeApi::Get().DispatchRelativePointer(m_view, a_phase);
		m_view.clear();
	}

	void RelativePointerSession::Drain()
	{
		if (m_view.empty()) return;
		if (!API::BridgeApi::Get().HasRelativePointer(m_view)) {
			TakeInput(true);
			m_view.clear();
			return;
		}
		const auto input = TakeInput(false);
		if (!DispatchMotion(input)) {
			TakeInput(true);
			m_view.clear();
		} else if (input.stop == Stop::kEnd) {
			Finish(API::RelativePointerPhase::kEnd);
		} else if (input.stop == Stop::kCancel) {
			Finish(API::RelativePointerPhase::kCancel);
		}
	}

	bool RelativePointerSession::AccumulateMotion(int a_dx, int a_dy)
	{
		return Submit({ .dx = static_cast<float>(a_dx), .dy = static_cast<float>(a_dy) });
	}

	bool RelativePointerSession::AccumulateWheel(int a_wheelDelta)
	{
		// Match DOM WheelEvent.deltaY: positive scrolls down, opposite Win32.
		return Submit({ .wheel = -static_cast<float>(a_wheelDelta) / 120.0f });
	}

	void RelativePointerSession::RequestEnd()
	{
		Submit({ .stop = Stop::kEnd });
	}

	void RelativePointerSession::RequestCancel()
	{
		Submit({ .stop = Stop::kCancel });
	}

	void RelativePointerSession::ReconcileOwner(std::string_view a_allowedView)
	{
		if (m_view != a_allowedView) Cancel();
	}
}
