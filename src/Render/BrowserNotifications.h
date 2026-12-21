#pragma once

#include "BrowserMessages.h"
#include "Core/GameSession.h"
#include "Core/Json.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace OSFUI
{
	struct BrowserNotification
	{
		enum class Kind { Web, Load, Fatal, Console, Log, Dead, Back };
		Kind           kind{ Kind::Web };
		std::string    view;
		std::string    text, detail;
		bool           failed{};
		int            code{};
		std::uint32_t  unsignedCode{};
		std::uint64_t  presentationEpoch{};
		std::uint64_t  session{};

		static BrowserNotification FromWeb(osfui::browser::msg::WebMessage a_message)
		{
			return { .kind = Kind::Web, .view = std::move(a_message.view),
				.text = std::move(a_message.json), .session = a_message.session };
		}

		// Return false if the tick must queue cache invalidation before replying.
		bool DispatchWeb(auto&& a_deliver, auto&& a_reply) const
		{
			const auto current = GameSession::Current();
			if (current != GameSession::Applied()) return false;
			if (session != current) {
				// A surviving page still needs its handshake. Never run an old
				// command against the replacement world, even in a local batch.
				const auto message = Json::Parse(text);
				if (!message || !message->is_object()) return true;
				const auto type = Json::Get(*message, "kind", "");
				if (type == "request") {
					const auto id = Json::Get(*message, "id", "");
					if (!id.empty() && id.size() <= 64) {
						a_reply(view, Json::Dump({ { "kind", "error" }, { "id", id },
							{ "payload", { { "code", "game-load" }, { "message", "the request was canceled by a game load" } } } }));
					}
					return true;
				}
				const bool hello = type == "send" && Json::Get(*message, "name", "") == "osfui.hello";
				if (!hello && type != "prisma.created" && type != "prisma.ready") return true;
			}
			a_deliver(view, text);
			return true;
		}

		std::size_t Bytes() const { return view.size() + text.size() + detail.size(); }
		bool Terminal() const { return kind == Kind::Fatal || kind == Kind::Dead; }
		bool Diagnostic() const { return kind == Kind::Console || kind == Kind::Log; }
		bool LifecycleBarrier() const { return Terminal() || kind == Kind::Load || kind == Kind::Back; }
	};

	class BrowserNotifications
	{
	public:
		bool Push(BrowserNotification value)
		{
			std::scoped_lock lock(mutex);
			const auto bytes = value.Bytes();
			auto& usage = UsageFor(value);
			// Diagnostics are best effort. Their separate allowance leaves room for functional
			// traffic and for the fatal/disconnect pair if the host actually fails.
			if (!usage.Fits(bytes)) return value.Diagnostic();
			notifications.push_back(std::move(value));
			++usage.count;
			usage.bytes += bytes;
			if (notifications.back().LifecycleBarrier()) drainThroughBarrier = notifications.size();
			return true;
		}

		std::deque<BrowserNotification> TakeBatch()
		{
			std::scoped_lock lock(mutex);
			std::deque<BrowserNotification> local;
			if (GameSession::ResetPending()) return local;
			if (!deferred.empty()) return std::exchange(deferred, {});
			if (notifications.empty()) return local;
			const auto notificationBytes = functional.bytes + diagnostic.bytes + terminal.bytes;
			// Under pressure consume a quarter of the pending work, within a hard per-tick
			// limit. Several overlay views share one host but have independent admission rates.
			const auto countBudget = std::clamp(notifications.size() / 4, kMinCountPerTick, kMaxCountPerTick);
			const auto byteBudget = std::clamp(notificationBytes / 4, kMinBytesPerTick, kMaxBytesPerTick);
			if (drainThroughBarrier == notifications.size() ||
				(notifications.size() <= countBudget && notificationBytes <= byteBudget)) {
				local.swap(notifications);
				ResetUsage();
			} else {
				// Deliver through a load/back/failure marker before the runtime checks deadlines
				// or applies presentation requests, keeping all earlier page messages in FIFO order.
				std::size_t bytes = 0;
				while (!notifications.empty()) {
					const auto nextBytes = notifications.front().Bytes();
					if (!local.empty() && local.size() >= drainThroughBarrier &&
						(local.size() >= countBudget || bytes + nextBytes > byteBudget)) break;
					bytes += nextBytes;
					local.push_back(std::move(notifications.front()));
					UsageFor(local.back()).Remove(nextBytes);
					notifications.pop_front();
				}
				drainThroughBarrier = 0;
			}
			return local;
		}

		// A load can interrupt a local batch. Keep its unprocessed tail ahead
		// of new traffic, including any subsequent navigation or failure.
		void DeferBatch(std::deque<BrowserNotification> tail)
		{
			std::scoped_lock lock(mutex);
			deferred = std::move(tail);
		}

		void DiscardView(std::string_view view)
		{
			// Queued work belongs to the outgoing document. A new page may reuse its view ID.
			std::scoped_lock lock(mutex);
			std::erase_if(deferred, [&](const BrowserNotification& item) { return item.view == view && !item.Terminal(); });
			std::erase_if(notifications, [&](const BrowserNotification& item) {
				if (item.view != view || item.Terminal()) return false;
				UsageFor(item).Remove(item.Bytes());
				return true;
			});
			drainThroughBarrier = 0;
			for (std::size_t i = 0; i < notifications.size(); ++i) {
				if (notifications[i].LifecycleBarrier()) drainThroughBarrier = i + 1;
			}
		}

		void Clear()
		{
			std::scoped_lock lock(mutex);
			deferred.clear();
			notifications.clear();
			ResetUsage();
		}

	private:
		static constexpr std::size_t kMinCountPerTick = 32, kMaxCountPerTick = 128;
		static constexpr std::size_t kMinBytesPerTick = 256 * 1024, kMaxBytesPerTick = 2 * 1024 * 1024;
		struct Allowance
		{
			std::size_t maxCount, maxBytes, count{}, bytes{};
			bool Fits(std::size_t addition) const { return count < maxCount && addition <= maxBytes - bytes; }
			void Remove(std::size_t removed) { --count; bytes -= removed; }
			void Reset() { count = bytes = 0; }
		};
		Allowance& UsageFor(const BrowserNotification& item)
		{
			if (item.Diagnostic()) return diagnostic;
			if (item.Terminal()) return terminal;
			return functional;
		}
		void ResetUsage()
		{
			functional.Reset();
			diagnostic.Reset();
			terminal.Reset();
			drainThroughBarrier = 0;
		}
		Allowance functional{ 1024, 32 * 1024 * 1024 };
		Allowance diagnostic{ 32, 256 * 1024 };
		Allowance terminal{ 2, 16 * 1024 * 1024 }; // fatal details and disconnect fit even at the 8 MiB wire limit
		std::mutex mutex;
		std::deque<BrowserNotification> notifications;
		std::deque<BrowserNotification> deferred; // At most one previously admitted batch.
		std::size_t drainThroughBarrier{};
	};
}
