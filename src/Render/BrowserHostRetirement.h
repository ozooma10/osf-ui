#pragma once

#include "BrowserBoundedQueue.h"

#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <vector>

namespace OSFUI
{
	// Runtime-owned retirement barrier. The old transport must finish before its
	// replacement can consume messages queued by page rehydration. No detached
	// work: destroying the owner waits for retirement before its resources die.
	// Not internally synchronized: the owner serializes Start, Push and TakeReady
	// (BrowserHostClient holds its stateMutex) and calls Pending/Wait from its thread.
	class BrowserHostRetirement
	{
	public:
		using Item = osfui::browser::BoundedQueue<std::string>::Item;
		struct Completion
		{
			std::vector<Item> replay;
			std::exception_ptr error;
			bool overflow{};
		};

		explicit BrowserHostRetirement(std::size_t capacity) : m_capacity(capacity) {}
		~BrowserHostRetirement() { Wait(); }

		bool Start(std::function<void()> retire)
		{
			if (Pending()) return false;
			m_replay.clear();
			m_overflow = false;
			m_work = std::async(std::launch::async, std::move(retire));
			return true;
		}
		[[nodiscard]] bool Pending() const { return m_work.valid(); }
		// Past capacity the message is dropped and the completion reports overflow.
		bool Push(std::string value, std::string key)
		{
			if (m_replay.size() >= m_capacity) { m_overflow = true; return false; }
			m_replay.push_back(Item{ std::move(value), std::move(key) });
			return true;
		}
		std::optional<Completion> TakeReady()
		{
			if (!Pending() || m_work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
			Completion result{ .replay = std::exchange(m_replay, {}), .overflow = m_overflow };
			try { m_work.get(); }
			catch (...) { result.error = std::current_exception(); }
			return result;
		}
		void Wait() { if (Pending()) m_work.wait(); }

	private:
		std::size_t m_capacity;
		std::vector<Item> m_replay;
		bool m_overflow{};
		std::future<void> m_work;
	};
}
