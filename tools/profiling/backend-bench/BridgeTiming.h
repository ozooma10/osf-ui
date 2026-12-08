#pragma once
#include <Windows.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>

namespace bench {
// QPC identifies the same instant across Windows processes. Calibrate the consumer pipe
// reader's existing steady_clock timestamp to it without adding work on that reader.
struct BridgeTiming {
    struct Row {
        std::string phase;
        long long send{}, written{}, received{}, drained{};
        double pageOrigin{}, pageReceived{}, pageSent{};
        bool counted{};
    };
    std::map<int, Row> rows;
    LARGE_INTEGER frequency{};
    long long anchor{};
    double steady{};
    static long long Tick() {
        LARGE_INTEGER t{};
        QueryPerformanceCounter(&t);
        return t.QuadPart;
    }
    BridgeTiming() {
        QueryPerformanceFrequency(&frequency);
        const auto before = Tick();
        steady = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        anchor = before + (Tick() - before) / 2;
    }
    long long FromSteady(double seconds) const {
        return anchor + static_cast<long long>((seconds - steady) * frequency.QuadPart);
    }
    void Receive(int id, double readerTime, bool counted, const nlohmann::json& payload) {
        const auto it = rows.find(id);
        if (it == rows.end()) return;
        auto& r = it->second;
        r.drained = Tick();
        r.received = FromSteady(readerTime);
        r.counted = counted;
        r.pageOrigin = payload.value("page_origin_ms", 0.0);
        r.pageReceived = payload.value("page_received_ms", 0.0);
        r.pageSent = payload.value("page_sent_ms", 0.0);
    }
    void Save(const std::filesystem::path& path) const {
        std::ofstream out(path);
        out << "id,phase,qpc_hz,send,written,received,drained,page_origin_ms,page_received_ms,page_sent_ms,in_budget_window\n";
        out.precision(17);
        for (const auto& [id, r] : rows)
            out << id << ',' << r.phase << ',' << frequency.QuadPart << ',' << r.send << ',' << r.written << ','
                << r.received << ',' << r.drained << ',' << r.pageOrigin << ',' << r.pageReceived << ',' << r.pageSent << ',' << r.counted << '\n';
        out.close();
        if (!out) throw std::runtime_error("could not save bridge-client.csv");
    }
};
}
