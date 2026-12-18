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
        static constexpr std::size_t maxCount = 64, maxBytes = 8u * 1024u * 1024u;
        enum class PushResult { Retained, Dropped, FirstDrop };
        // FirstDrop reports the first loss since the last Take(), for a one-time warning.
        PushResult Push(std::string payload)
        {
            bool retainedAll = payload.size() <= maxBytes;
            if (retainedAll) {
                while (!messages_.empty() && (messages_.size() >= maxCount || bytes_ + payload.size() > maxBytes)) {
                    bytes_ -= messages_.front().size(); messages_.pop_front(); retainedAll = false;
                }
                bytes_ += payload.size(); messages_.push_back(std::move(payload));
            }
            if (retainedAll) return PushResult::Retained;
            return std::exchange(dropped_, true) ? PushResult::Dropped : PushResult::FirstDrop;
        }
        [[nodiscard]] bool Empty() const noexcept { return messages_.empty(); }
        std::deque<std::string> Take() { bytes_ = 0; dropped_ = false; return std::exchange(messages_, {}); }
    private:
        std::deque<std::string> messages_;
        std::size_t bytes_{};
        bool dropped_{};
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
