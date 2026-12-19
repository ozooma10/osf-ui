#include "Render/SharedFrameConsumer.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

namespace OSFUI
{
	void SharedFrameConsumer::CloseHandles(SharedRingDesc& a_ring)
	{
		for (auto*& handle : a_ring.slotHandles) {
			if (handle) {
				::CloseHandle(std::exchange(handle, nullptr));
			}
		}
		if (a_ring.produceFence) {
			::CloseHandle(std::exchange(a_ring.produceFence, nullptr));
		}
		if (a_ring.sharedMemory) {
			::CloseHandle(std::exchange(a_ring.sharedMemory, nullptr));
		}
	}

	SharedFrameConsumer::~SharedFrameConsumer()
	{
		if (m_pendingRing) {
			CloseHandles(*m_pendingRing);
		}
	}

	void SharedFrameConsumer::AnnounceRing(SharedRingDesc a_ring)
	{
		std::scoped_lock lock(m_mutex);
		if (m_pendingRing) {
			CloseHandles(*m_pendingRing);
		}
		a_ring.generation = ++m_nextGeneration;
		m_state.BeginRing(a_ring);
		m_ringFailed.store(false);
		m_hasReleases.store(false, std::memory_order_release);
		m_pendingRing = a_ring;
		m_hasPendingRing.store(true, std::memory_order_release);
	}

	void SharedFrameConsumer::Disconnect()
	{
		std::scoped_lock lock(m_mutex);
		m_state.Disconnect();
		m_ringFailed.store(false);
		m_hasReleases.store(false, std::memory_order_release);
		if (m_pendingRing) {
			CloseHandles(*m_pendingRing);
		}
		m_pendingRing.reset();
		m_hasPendingRing.store(false, std::memory_order_release);
	}

	std::optional<SharedRingDesc> SharedFrameConsumer::TakeRingIfIdle()
	{
		if (!m_hasPendingRing.load(std::memory_order_acquire)) return std::nullopt;
		std::scoped_lock lock(m_mutex);
		if (m_state.HasReads()) return std::nullopt;
		m_hasPendingRing.store(false, std::memory_order_release);
		return std::exchange(m_pendingRing, std::nullopt);
	}
}
