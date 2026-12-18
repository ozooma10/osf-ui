#pragma once

#include "API/PapyrusApi.h"

#include <unordered_set>
#include <utility>

namespace OSFUI
{
	class MessageBridge;
}

namespace OSFUI::API::Papyrus
{
	enum class SessionEvent { PreLoad, PostLoad, NewGame };
	void OnSessionEvent(SessionEvent a_event);
	void PruneRequests(const MessageBridge& a_bridge);

	// Only an actual load has a matching PostLoad (including failed loads).
	constexpr bool SuspendsDispatch(SessionEvent a_event) { return a_event == SessionEvent::PreLoad; }

	// Protected by the session lock. Reserve space for a rejection before dispatch.
	class ReplyTokens
	{
	public:
		static constexpr std::size_t kCapacity = 512;

		bool Reserve(std::uint64_t a_token, const PendingBatch& a_batch)
		{
			return m_tokens.size() + a_batch.replies.size() < kCapacity && m_tokens.insert(a_token).second;
		}

		bool Settle(ViewReply a_reply, PendingBatch& a_batch)
		{
			const auto it = m_tokens.find(a_reply.token);
			if (it == m_tokens.end() || a_batch.replies.size() >= kCapacity) return false;
			a_batch.replies.push_back(std::move(a_reply));
			m_tokens.erase(it);
			return true;
		}

		bool Contains(std::uint64_t a_token) const { return m_tokens.contains(a_token); }
		void Clear() { m_tokens.clear(); }
		void Prune(auto a_isPending)
		{
			std::erase_if(m_tokens, [&](auto token) { return !a_isPending(token); });
		}

	private:
		std::unordered_set<std::uint64_t> m_tokens;
	};
}
