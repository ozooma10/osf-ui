#include "Input/RelativePointerSession.h"

#include "API/BridgeApi.h"

namespace OSFUI
{
	void RelativePointerSession::ClearState(bool a_advanceGeneration)
	{
		auto current = m_state.load(std::memory_order_acquire);
		for (;;) {
			const auto gen = (current >> kGenShift) + (a_advanceGeneration ? 1ull : 0ull);
			const auto next = PackState(gen, false, Stop::kNone);
			if (m_state.compare_exchange_weak(current, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
				return;
			}
		}
	}

	RelativePointerSession::Stop RelativePointerSession::TakeStop()
	{
		auto current = m_state.load(std::memory_order_acquire);
		for (;;) {
			const auto stop = StopOf(current);
			if (stop == Stop::kNone) return Stop::kNone;
			const auto next = current & ~kStopMask;
			if (m_state.compare_exchange_weak(current, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
				return stop;
			}
		}
	}

	bool RelativePointerSession::Begin(std::string_view a_viewId)
	{
		if (IsActiveState(m_state.load(std::memory_order_acquire)) && m_view == a_viewId) {
			return true;
		}
		if (!m_view.empty()) {
			Finish(API::RelativePointerPhase::kCancel);
		}
		m_dx.store(0.0f, std::memory_order_relaxed);
		m_dy.store(0.0f, std::memory_order_relaxed);
		m_wheel.store(0.0f, std::memory_order_relaxed);
		m_view = a_viewId;
		auto current = m_state.load(std::memory_order_acquire);
		for (;;) {
			const auto next = PackState((current >> kGenShift) + 1ull, true, Stop::kNone);
			if (m_state.compare_exchange_weak(current, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
				break;
			}
		}
		if (!API::BridgeApi::Get().DispatchRelativePointer(m_view, API::RelativePointerPhase::kBegin)) {
			ClearState(true);
			m_view.clear();
			return false;
		}
		return true;
	}

	void RelativePointerSession::End(std::string_view a_viewId)
	{
		if (!m_view.empty() && m_view == a_viewId) {
			Finish(API::RelativePointerPhase::kEnd);
		}
	}

	void RelativePointerSession::Cancel(std::string_view a_viewId)
	{
		if (m_view.empty() || (!a_viewId.empty() && m_view != a_viewId)) {
			return;
		}
		Finish(API::RelativePointerPhase::kCancel);
	}

	void RelativePointerSession::Finish(API::RelativePointerPhase a_phase)
	{
		if (m_view.empty()) {
			return;
		}
		ClearState(true);
		const float dx = m_dx.exchange(0.0f, std::memory_order_acq_rel);
		const float dy = m_dy.exchange(0.0f, std::memory_order_acq_rel);
		const float wheel = m_wheel.exchange(0.0f, std::memory_order_acq_rel);
		if (dx != 0.0f || dy != 0.0f || wheel != 0.0f) {
			API::BridgeApi::Get().DispatchRelativePointer(m_view, API::RelativePointerPhase::kUpdate, dx, dy, wheel);
		}
		API::BridgeApi::Get().DispatchRelativePointer(m_view, a_phase);
		m_view.clear();
		// A racing WndProc add may land after the exchanges above; don't leak it to the next owner.
		m_dx.store(0.0f, std::memory_order_relaxed);
		m_dy.store(0.0f, std::memory_order_relaxed);
		m_wheel.store(0.0f, std::memory_order_relaxed);
	}

	void RelativePointerSession::Drain()
	{
		if (m_view.empty()) {
			m_dx.store(0.0f, std::memory_order_relaxed);
			m_dy.store(0.0f, std::memory_order_relaxed);
			m_wheel.store(0.0f, std::memory_order_relaxed);
			TakeStop();
			return;
		}
		if (!API::BridgeApi::Get().HasRelativePointer(m_view)) {
			ClearState(true);
			m_view.clear();
			m_dx.store(0.0f, std::memory_order_relaxed);
			m_dy.store(0.0f, std::memory_order_relaxed);
			m_wheel.store(0.0f, std::memory_order_relaxed);
			return;
		}
		const float dx = m_dx.exchange(0.0f, std::memory_order_acq_rel);
		const float dy = m_dy.exchange(0.0f, std::memory_order_acq_rel);
		const float wheel = m_wheel.exchange(0.0f, std::memory_order_acq_rel);
		if (dx != 0.0f || dy != 0.0f || wheel != 0.0f) {
			if (!API::BridgeApi::Get().DispatchRelativePointer(m_view, API::RelativePointerPhase::kUpdate, dx, dy, wheel)) {
				ClearState(true);
				m_view.clear();
				return;
			}
		}
		const auto stop = TakeStop();
		if (stop == Stop::kEnd) {
			Finish(API::RelativePointerPhase::kEnd);
		} else if (stop == Stop::kCancel) {
			Finish(API::RelativePointerPhase::kCancel);
		}
	}

	bool RelativePointerSession::AccumulateMotion(int a_dx, int a_dy)
	{
		if (!IsActiveState(m_state.load(std::memory_order_acquire))) {
			return false;
		}
		if (a_dx != 0) {
			m_dx.fetch_add(static_cast<float>(a_dx), std::memory_order_relaxed);
		}
		if (a_dy != 0) {
			m_dy.fetch_add(static_cast<float>(a_dy), std::memory_order_relaxed);
		}
		return true;
	}

	bool RelativePointerSession::AccumulateWheel(int a_wheelDelta)
	{
		if (!IsActiveState(m_state.load(std::memory_order_acquire))) return false;
		// Match DOM WheelEvent.deltaY: positive scrolls down, opposite Win32.
		m_wheel.fetch_add(-static_cast<float>(a_wheelDelta) / 120.0f, std::memory_order_relaxed);
		return true;
	}

	void RelativePointerSession::RequestStop(Stop a_stop)
	{
		auto current = m_state.load(std::memory_order_acquire);
		while (IsActiveState(current)) {
			const auto next = PackState(current >> kGenShift, false, a_stop);
			if (m_state.compare_exchange_weak(current, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
				return;
			}
		}
	}

	void RelativePointerSession::RequestEnd()
	{
		RequestStop(Stop::kEnd);
	}

	void RelativePointerSession::RequestCancel()
	{
		RequestStop(Stop::kCancel);
	}

	void RelativePointerSession::ReconcileOwner(std::string_view a_allowedView)
	{
		if (m_view != a_allowedView) Cancel();
	}
}
