#pragma once

#include <Windows.h>
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>

namespace osfui::webview2 {
// Only enabled by the standalone benchmark. Each stage has a single producer.
// No page text, URLs or command lines are retained. Save after joining both IPC threads.
class BridgeTrace {
public:
    enum Stage { Read, Dispatch, Post, PostReturned, Callback, Enqueue, Write, Count };
    BridgeTrace() { waits_.reserve(65536); }
    void WaitReturned(std::int64_t begin, std::int64_t end, DWORD result) {
        if (waits_.size() < waits_.capacity()) waits_.push_back({begin,end,result});
        else ++droppedWaits_;
    }
    static std::int64_t Tick() {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        return now.QuadPart;
    }
    void Wire(Stage stage, const std::string& wire) {
        if (wire.size() > 4096 || wire.find(Name(stage)) == std::string::npos) return;
        const auto time = Tick();
        auto parsed = nlohmann::json::parse(wire, nullptr, false);
        if (parsed.is_object() && parsed.contains("view") && parsed["view"] == "bench/main" && parsed.contains("json") && parsed["json"].is_string())
            Page(stage, parsed["json"].get_ref<const std::string&>(), time);
    }
    void Page(Stage stage, const std::string& message, std::int64_t time) {
        if (message.size() > 4096 || message.find(Name(stage)) == std::string::npos) return;
        auto packet = nlohmann::json::parse(message, nullptr, false);
        if (!packet.is_object() || !packet.contains("name") || packet["name"] != Name(stage) || !packet.contains("payload")) return;
        const auto& payload = packet["payload"];
        if (!payload.is_object() || !payload.contains("bridge_trace") || payload["bridge_trace"] != true ||
            !payload.contains("id") || !payload["id"].is_number_unsigned()) return;
        auto& entries = entries_[stage];
        // Six one-hour workload windows at ten probes per second fit below this bound.
        if (entries.size() < 250000) entries.push_back({payload["id"].get<std::uint64_t>(), time});
    }
    bool Save(const std::filesystem::path& path) const {
        std::ofstream out(path);
        out << "id,stage,qpc\n";
        constexpr std::array names{"read","dispatch","post","post_returned","callback","enqueue","write"};
        for (std::size_t i = 0; i < entries_.size(); ++i)
            for (const auto& entry : entries_[i]) out << entry.id << ',' << names[i] << ',' << entry.time << '\n';
        out.close();
        if (!out) return false;
        std::ofstream waits(path.parent_path() / "bridge-host-waits.csv");
        waits << "start_qpc,end_qpc,wait_result,dropped_rows\n";
        for (const auto& row : waits_)
            waits << row.begin << ',' << row.end << ',' << row.result << ',' << droppedWaits_ << '\n';
        waits.close();
        return static_cast<bool>(waits);
    }
private:
    static const char* Name(Stage stage) { return stage <= PostReturned ? "bench.ping" : "bench.pong"; }
    struct Entry { std::uint64_t id; std::int64_t time; };
    struct Wait { std::int64_t begin, end; DWORD result; };
    std::vector<Wait> waits_;
    std::size_t droppedWaits_{};
    std::array<std::vector<Entry>, Count> entries_;
};
}
