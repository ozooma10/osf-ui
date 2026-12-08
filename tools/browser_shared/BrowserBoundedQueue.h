#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace osfui::browser
{
	inline std::string GameMessageCoalesceKey(std::string_view a_type,
		std::string_view a_kind = {}, std::string_view a_identity = {})
	{
		if (a_type == "mouse" && a_kind == "move") return "mouse.move";
		if (a_type == "resize" || a_type == "focus") return std::string(a_type);
		if ((a_type == "setHidden" || a_type == "setOrder") &&
			!a_identity.empty()) {
			return std::string(a_type) + ":" + std::string(a_identity);
		}
		return {};
	}

	template <class T>
	class BoundedQueue
	{
	public:
		struct Item
		{
			T           value;
			std::string coalesceKey;
		};

		enum class PushResult
		{
			Queued,
			Coalesced,
			Full,
			Closed
		};

		explicit BoundedQueue(std::size_t a_capacity) :
			m_capacity(a_capacity)
		{}

		PushResult Push(T a_value, std::string a_coalesceKey = {})
		{
			std::unique_lock lock(m_mutex);
			if (m_closed) return PushResult::Closed;
			if (!a_coalesceKey.empty() && !m_items.empty() &&
				m_items.back().coalesceKey == a_coalesceKey) {
				m_items.back() = Item{ std::move(a_value), std::move(a_coalesceKey) };
				return PushResult::Coalesced;
			}
			if (m_items.size() >= m_capacity) return PushResult::Full;
			m_items.push_back(Item{ std::move(a_value), std::move(a_coalesceKey) });
			lock.unlock();
			m_ready.notify_one();
			return PushResult::Queued;
		}

		bool Prepend(std::vector<Item> a_items)
		{
			std::unique_lock lock(m_mutex);
			if (m_closed || a_items.size() > m_capacity - m_items.size()) return false;
			m_items.insert(m_items.begin(),
				std::make_move_iterator(a_items.begin()),
				std::make_move_iterator(a_items.end()));
			lock.unlock();
			m_ready.notify_one();
			return true;
		}

		// Startup state is sent before ordinary traffic and does not consume its queue capacity.
		bool SetBootstrap(std::vector<Item> a_items)
		{
			std::unique_lock lock(m_mutex);
			if (m_closed || !m_bootstrap.empty()) return false;
			m_bootstrap = std::move(a_items);
			lock.unlock();
			m_ready.notify_one();
			return true;
		}

		bool WaitPop(Item& a_item)
		{
			std::unique_lock lock(m_mutex);
			m_ready.wait(lock, [this] { return m_closed || !m_bootstrap.empty() || !m_items.empty(); });
			return PopLocked(a_item);
		}

		bool TryPop(Item& a_item)
		{
			std::scoped_lock lock(m_mutex);
			return PopLocked(a_item);
		}

		void Clear()
		{
			std::scoped_lock lock(m_mutex);
			ClearLocked();
		}

		void Close()
		{
			{
				std::scoped_lock lock(m_mutex);
				m_closed = true;
			}
			m_ready.notify_all();
		}

		void Reset()
		{
			std::scoped_lock lock(m_mutex);
			ClearLocked();
			m_closed = false;
		}

		[[nodiscard]] std::size_t Size() const
		{
			std::scoped_lock lock(m_mutex);
			return m_bootstrap.size() - m_nextBootstrap + m_items.size();
		}

	private:
		bool PopLocked(Item& a_item)
		{
			if (!m_bootstrap.empty()) {
				a_item = std::move(m_bootstrap[m_nextBootstrap]);
				if (++m_nextBootstrap == m_bootstrap.size()) {
					std::vector<Item>().swap(m_bootstrap);
					m_nextBootstrap = 0;
				}
				return true;
			}
			if (m_items.empty()) return false;
			a_item = std::move(m_items.front());
			m_items.pop_front();
			return true;
		}

		void ClearLocked()
		{
			std::vector<Item>().swap(m_bootstrap);
			m_nextBootstrap = 0;
			m_items.clear();
		}

		std::size_t m_capacity;
		mutable std::mutex m_mutex;
		std::condition_variable m_ready;
		std::deque<Item> m_items;
		std::vector<Item> m_bootstrap;
		std::size_t m_nextBootstrap{};
		bool m_closed{ false };
	};
}
