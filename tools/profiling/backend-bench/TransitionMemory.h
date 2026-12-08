#pragma once
#include "JobProcesses.h"

#include <Windows.h>
#include <Psapi.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace bench {

// Diagnostic only. The worker owns its process handles and never queries WMI, PDH or the UI.
class TransitionMemory {
    using Clock = std::chrono::steady_clock;
    using Json = nlohmann::json;
    static constexpr std::chrono::milliseconds interval{50};
    static constexpr std::chrono::milliseconds discoveryInterval{250};
    static constexpr double bytesPerMib = 1048576.0;
    struct Reading {
        double time{};
        uint64_t bytes{};
        unsigned missing{};
        std::vector<std::pair<DWORD, uint64_t>> byPid;
    };
    HANDLE job_;
    std::map<DWORD, ProcessHandle> handles_;
    JobProcesses membership_;
    std::vector<Reading> readings_;
    unsigned unavailable_{};
    std::exception_ptr failure_;
    std::jthread worker_; // Joined before members it uses are destroyed, including on phase failure.

    static double Now() {
        return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
    }

    void Discover() {
        unavailable_ = 0;
        for (const auto id : membership_.Read(job_)) {
            const auto pid = static_cast<DWORD>(id);
            if (handles_.contains(pid)) continue;
            auto process = OpenJobProcess(job_, pid);
            if (process) handles_.emplace(pid, std::move(process));
            else ++unavailable_;
        }
    }

    void Capture() {
        Reading reading;
        reading.time = Now();
        reading.missing = unavailable_;
        for (auto it = handles_.begin(); it != handles_.end();) {
            const HANDLE process = it->second.get();
            if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
                it = handles_.erase(it);
                continue;
            }
            PROCESS_MEMORY_COUNTERS_EX counters{};
            if (GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
                reading.bytes += counters.PrivateUsage;
                reading.byPid.emplace_back(it->first, counters.PrivateUsage);
            } else {
                ++reading.missing;
            }
            ++it;
        }
        readings_.push_back(std::move(reading));
    }

public:
    explicit TransitionMemory(HANDLE job) : job_(job) {
        Discover();
        Capture(); // Capture the previous state before sending any navigation or mode commands.
        worker_ = std::jthread([this](std::stop_token stop) {
            try {
                auto discoverAt = Clock::now() + discoveryInterval;
                while (!stop.stop_requested()) {
                    std::this_thread::sleep_for(interval);
                    if (stop.stop_requested()) break;
                    if (Clock::now() >= discoverAt) {
                        Discover();
                        discoverAt = Clock::now() + discoveryInterval;
                    }
                    Capture();
                }
            } catch (...) { failure_ = std::current_exception(); }
        });
    }

    Json Finish(double warmupStart, double steadyStart, double end, const std::map<DWORD,std::string>& roles) {
        worker_.request_stop();
        worker_.join();
        if (failure_) std::rethrow_exception(failure_);
        const double start = readings_.front().time;
        Json samples = Json::array();
        std::map<std::string, const Reading*> peaks{{"phase",nullptr},{"transition",nullptr},{"warmup",nullptr},{"steady",nullptr}};
        for (const auto& sample : readings_) {
            if (sample.time > end) break;
            const auto stage = sample.time < warmupStart ? "transition" : sample.time < steadyStart ? "warmup" : "steady";
            samples.push_back({{"seconds",sample.time-start},{"stage",stage},{"private_commit_mib",sample.bytes/bytesPerMib},
                               {"processes",sample.byPid.size()},{"unreadable_processes",sample.missing}});
            for (auto* peak : {&peaks.at("phase"), &peaks.at(stage)}) {
                if (!sample.byPid.empty() && (!*peak || (*peak)->bytes < sample.bytes)) *peak = &sample;
            }
        }
        Json peakRows;
        for (const auto& [stage, peak] : peaks) {
            if (!peak) { peakRows[stage] = nullptr; continue; }
            Json processes = Json::object();
            for (const auto& [pid, bytes] : peak->byPid) {
                auto role = roles.find(pid);
                processes[std::to_string(pid)] = {{"role",role == roles.end() ? "unknown" : role->second},{"private_commit_mib",bytes/bytesPerMib}};
            }
            peakRows[stage] = {{"seconds",peak->time-start},{"private_commit_mib",peak->bytes/bytesPerMib},
                               {"unreadable_processes",peak->missing},{"per_process",std::move(processes)}};
        }
        return {{"interval_ms",interval.count()},{"discovery_interval_ms",discoveryInterval.count()},
                {"warmup_start_seconds",warmupStart-start},{"steady_start_seconds",steadyStart-start},{"end_seconds",end-start},
                {"peaks",std::move(peakRows)},{"samples",std::move(samples)}};
    }
};
}
