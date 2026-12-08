#pragma once
#include <map>
#include <optional>
#include <vector>

namespace bench {
// IDs increase across phases. Each phase owns precisely the pings it sent,
// including replies arriving after its frame measurement window.
struct PhasePings {
    struct SlowReply { int id; double sent, received; };
    struct SendGap { int id; double previous, sent; };
    static constexpr double intervalSeconds = .1;
    std::map<int,double> pending;
    std::vector<double> elapsedMs;
    std::vector<SlowReply> slow;
    std::vector<SendGap> gaps;
    double lastSend{}, longestGapMs{};
    unsigned sent{},late{};

    void Send(int id, double now) {
        if(sent) {
            const double gap = now-lastSend;
            if(gap*1000 > longestGapMs)longestGapMs=gap*1000;
            if(gap >= 2*intervalSeconds)gaps.push_back({id,lastSend,now});
        }
        lastSend=now;
        pending.emplace(id,now);
        ++sent;
    }
    bool Receive(int id, double received, double windowEnd, std::optional<double> thresholdMs = {}) {
        const auto request=pending.find(id);
        if(request==pending.end())return false;
        const double elapsed=(received-request->second)*1000;
        elapsedMs.push_back(elapsed);
        if(thresholdMs && elapsed>*thresholdMs)slow.push_back({id,request->second,received});
        if(received>=windowEnd)++late;
        pending.erase(request);
        return true;
    }
};
}
