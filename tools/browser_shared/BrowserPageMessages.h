#pragma once
#include "BrowserProtocol.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <utility>

namespace osfui::browser
{
    // Game-to-page messages that arrive before the page bridge is ready.
    // Bounded and drop-oldest; an oversized payload is dropped on its own.
    class PendingMessages
    {
    public:
        // The browser UI thread can receive SetSession while the renderer is
        // still in an old JS task. Only an ordered reply from that document
        // opens the new session. Zero always fails the game's dispatch check.
        std::string BeginSession(std::uint64_t session)
        {
            marker_ = std::string(kSessionPrefix) + std::to_string(session);
            return marker_;
        }
        [[nodiscard]] std::uint64_t Session(std::uint64_t current) const noexcept
        {
            // The outgoing document can still post between Navigate and commit.
            return !awaitingCommit_ && marker_.empty() ? current : 0;
        }
        bool ConsumeSessionAck(std::string_view text)
        {
            if (!text.starts_with(kSessionPrefix)) return false;
            if (text == marker_) marker_.clear();
            return true;
        }

        // An explicit Navigate starts a new queue immediately, even if the
        // controller is asleep. Keep messages for that document at commit.
        // A page-initiated navigation has no such command, so rotate at commit.
        void BeginNavigation()
        {
            Discard();
            awaitingCommit_ = true;
        }
        [[nodiscard]] bool AwaitingCommit() const noexcept { return awaitingCommit_; }
        void CommitNavigation()
        {
            if (!std::exchange(awaitingCommit_, false)) Discard();
            // An explicitly requested new document has no previous session.
            marker_.clear();
        }
        void Discard()
        {
            messages_.clear();
            marker_.clear();
            bytes_ = 0;
            dropped_ = awaitingCommit_ = false;
        }
        static constexpr std::size_t maxCount = 64, maxBytes = 8u * 1024u * 1024u;
        enum class PushResult { Retained, Dropped, FirstDrop };
        // FirstDrop reports the first loss since the last Take(), for a one-time warning.
        PushResult Push(std::string payload)
        {
            bool retainedAll = payload.size() <= maxBytes;
            if (retainedAll) {
                while (!messages_.empty() && (messages_.size() >= maxCount || bytes_ + payload.size() > maxBytes)) {
                    // Never evict a pending reset when a suspended page receives a burst.
                    auto victim = messages_.begin();
                    if (!marker_.empty() && *victim == marker_) {
                        ++victim;
                        if (victim == messages_.end())
                            return std::exchange(dropped_, true) ? PushResult::Dropped : PushResult::FirstDrop;
                    }
                    bytes_ -= victim->size();
                    messages_.erase(victim);
                    retainedAll = false;
                }
                bytes_ += payload.size(); messages_.push_back(std::move(payload));
            }
            if (retainedAll) return PushResult::Retained;
            return std::exchange(dropped_, true) ? PushResult::Dropped : PushResult::FirstDrop;
        }
        [[nodiscard]] bool Empty() const noexcept { return messages_.empty(); }
        std::deque<std::string> Take()
        {
            // A late greeting from the previous page cannot drain startup work.
            if (awaitingCommit_) return {};
            bytes_ = 0;
            dropped_ = false;
            return std::exchange(messages_, {});
        }
    private:
        static constexpr std::string_view kSessionPrefix = "__osfui.session:";
        std::string marker_;
        std::deque<std::string> messages_;
        std::size_t bytes_{};
        bool dropped_{};
        bool awaitingCommit_{};
    };

    // Page-to-host admission: 64 KiB per message and 128 accepted messages per
    // one-second window. Each kind of rejection carries its warning only once.
    class PageMessageGate
    {
    public:
        struct Admission
        {
            bool accepted{ true };
            std::string_view warning; // non-empty on the first rejection of its kind
        };
        Admission AdmitSize(std::size_t bytes)
        {
            if (bytes <= kMaxPageMessageBytes) return {};
            return { false, std::exchange(sizeWarned_, true) ? std::string_view{} :
                "dropped page message over the 64 KiB limit" };
        }
        Admission AdmitRate(std::uint64_t nowMs)
        {
            if (windowStart_ == 0 || nowMs - windowStart_ >= 1000) { windowStart_ = nowMs; count_ = 0; }
            if (count_ < kMaxPageMessagesPerSecond) { ++count_; return {}; }
            return { false, std::exchange(rateWarned_, true) ? std::string_view{} :
                "page-message rate exceeded 128/s; excess messages are dropped" };
        }
    private:
        std::uint64_t windowStart_{};
        std::uint32_t count_{};
        bool sizeWarned_{}, rateWarned_{};
    };
}
