#pragma once

#include "Render/SharedFrameState.h"

#include <mutex>
#include <atomic>

namespace OSFUI
{
	// Shared by transport and compositor. Never write pipes or wait for the GPU under this lock.
	// Hold new ring handles here until old GPU reads finish.
	class SharedFrameConsumer
	{
	public:
		~SharedFrameConsumer();
		void AnnounceRing(SharedRingDesc a_ring);
		void Disconnect();
		void RequestSharedMemory() { m_useSharedMemory.store(true); }
		bool TakeSharedMemoryRequest() { return m_useSharedMemory.exchange(false); }
		void ReportRingFailure(std::uint64_t a_generation)
		{
			std::scoped_lock lock(m_mutex);
			if (m_state.RejectRing(a_generation)) m_ringFailed.store(true);
		}
		bool TakeRingFailure() { return m_ringFailed.exchange(false); }
		bool HasPendingRing() const { return m_hasPendingRing.load(std::memory_order_acquire); }
		std::optional<SharedRingDesc> TakeRingIfIdle();
		static void CloseHandles(SharedRingDesc& a_ring);

		void SetPresentation(std::uint64_t a_epoch, bool a_accept)
		{
			std::scoped_lock lock(m_mutex);
			m_state.SetPresentation(a_epoch, a_accept);
			SyncReleasesLocked();
		}
		void SetVisible(bool a_visible)
		{
			std::scoped_lock lock(m_mutex);
			m_state.SetVisible(a_visible);
			SyncReleasesLocked();
		}
		void BeginPreparation()
		{
			std::scoped_lock lock(m_mutex);
			m_state.BeginPreparation();
			SyncReleasesLocked();
		}
		void EndPreparation(bool a_commit)
		{
			std::scoped_lock lock(m_mutex);
			m_state.EndPreparation(a_commit);
			SyncReleasesLocked();
		}
		// A publication can arrive before its ring has been adopted.
		bool RevealReady(std::uint64_t a_generation, std::uint64_t a_produced, std::uint32_t a_width, std::uint32_t a_height) const
		{
			const auto frame = Latest();
			return frame && a_produced != UINT64_MAX && frame->ringGeneration == a_generation &&
				frame->frameIndex <= a_produced && frame->width == a_width && frame->height == a_height;
		}
		bool PreparationReady(std::uint64_t a_generation, std::uint64_t a_produced, std::uint32_t a_width, std::uint32_t a_height) const
		{
			std::scoped_lock lock(m_mutex);
			return m_state.PreparationReady(a_generation, a_produced, a_width, a_height);
		}
		SharedFrameState::PublishResult Publish(std::uint32_t a_slot, std::uint64_t a_serial, std::uint32_t a_width, std::uint32_t a_height, std::uint64_t a_epoch, bool a_complete = true)
		{
			std::scoped_lock lock(m_mutex);
			const auto result = m_state.Publish(a_slot, a_serial, a_width, a_height, a_epoch, a_complete);
			SyncReleasesLocked();
			return result;
		}
		std::optional<FrameBufferView> Latest() const
		{
			std::scoped_lock lock(m_mutex);
			return m_state.Latest();
		}
		std::optional<FrameBufferView> Record(std::uintptr_t a_list, std::uint64_t a_generation, std::uint64_t a_produced)
		{
			std::scoped_lock lock(m_mutex);
			auto result = m_state.Record(a_list, a_generation, a_produced);
			m_hasRecorded.store(m_state.HasRecorded(), std::memory_order_release);
			SyncReleasesLocked();
			return result;
		}
		bool HasRecorded() const { return m_hasRecorded.load(std::memory_order_acquire); }
		void DiscardRecorded(std::uintptr_t a_list)
		{
			std::scoped_lock lock(m_mutex);
			m_state.DiscardRecorded(a_list);
			m_hasRecorded.store(m_state.HasRecorded(), std::memory_order_release);
			SyncReleasesLocked();
		}
		bool HasRecorded(std::span<const std::uintptr_t> a_lists) const
		{
			std::scoped_lock lock(m_mutex);
			return m_state.HasRecorded(a_lists);
		}
		void Submitted(std::span<const std::uintptr_t> a_lists, std::uintptr_t a_queue, std::uint64_t a_value)
		{
			std::scoped_lock lock(m_mutex);
			m_state.Submitted(a_lists, a_queue, a_value);
			m_hasRecorded.store(m_state.HasRecorded(), std::memory_order_release);
		}
		void Completed(std::uintptr_t a_queue, std::uint64_t a_value)
		{
			std::scoped_lock lock(m_mutex);
			m_state.Completed(a_queue, a_value);
			SyncReleasesLocked();
		}
		bool HasReads() const
		{
			std::scoped_lock lock(m_mutex);
			return m_state.HasReads();
		}
		SharedFrameState::Releases TakeReleases()
		{
			if (!m_hasReleases.load(std::memory_order_acquire)) return {};
			std::scoped_lock lock(m_mutex);
			m_hasReleases.store(false, std::memory_order_release);
			return m_state.TakeReleases();
		}

	private:
		void SyncReleasesLocked()
		{
			if (m_state.HasReleases()) m_hasReleases.store(true, std::memory_order_release);
		}

		mutable std::mutex m_mutex;
		SharedFrameState m_state;
		std::atomic_bool m_useSharedMemory{ false };
		std::atomic_bool m_ringFailed{ false };
		std::atomic_bool m_hasRecorded{ false };    // queue-hook fast path; state owns the truth
		std::atomic_bool m_hasPendingRing{ false }; // tick-thread fast path; m_pendingRing owns the truth
		std::atomic_bool m_hasReleases{ false };    // tick-thread fast path; m_state owns the truth
		std::optional<SharedRingDesc> m_pendingRing;
		std::uint64_t m_nextGeneration{ 0 };
	};
}
