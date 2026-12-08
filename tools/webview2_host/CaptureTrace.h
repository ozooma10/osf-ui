#pragma once

#include <Windows.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace osfui::webview2
{
	// Host STA only. Store fixed-size rows without allocating or doing file I/O
	// in the callback. A WGC source timestamp uses QPC's epoch in 100 ns units.
	class CaptureTrace
	{
	public:
		struct Row
		{
			const char* kind{};
			const char* outcome{ "empty" };
			std::uint64_t epoch{}, serial{};
			std::int32_t slot{ -1 };
			std::int64_t sourceTime{}, start{}, acquired{}, copy{}, publish{}, enqueued{}, end{};
		};

		static std::int64_t Now() noexcept
		{
			LARGE_INTEGER qpc{};
			::QueryPerformanceCounter(&qpc);
			return qpc.QuadPart;
		}

		struct Finish
		{
			Row* row{};
			~Finish() { if (row) row->end = Now(); }
		};

		void Open(const std::filesystem::path& hostLog)
		{
			wchar_t value[2]{};
			if (hostLog.empty() || ::GetEnvironmentVariableW(L"OSFUI_WGC_TRACE", value, 2) != 1 || value[0] != L'1') return;
			rows.reserve(32768);
			path = hostLog.parent_path() / L"wgc-timing.csv";
		}

		Row* Begin(const char* kind, std::uint64_t epoch)
		{
			if (path.empty()) return nullptr;
			if (rows.size() == rows.capacity()) {
				++dropped;
				return nullptr;
			}
			auto& row = rows.emplace_back();
			row.kind = kind;
			row.epoch = epoch;
			row.start = Now();
			return &row;
		}

		bool Save() const
		{
			if (path.empty()) return true;
			LARGE_INTEGER frequency{};
			::QueryPerformanceFrequency(&frequency);
			std::ofstream file(path);
			file << "kind,outcome,epoch,serial,slot,source_100ns,start_qpc,acquired_qpc,copy_qpc,publish_qpc,enqueued_qpc,end_qpc,qpc_frequency,dropped_rows\n";
			for (const auto& r : rows) {
				file << r.kind << ',' << r.outcome << ',' << r.epoch << ',' << r.serial << ',' << r.slot << ','
					<< r.sourceTime << ',' << r.start << ',' << r.acquired << ',' << r.copy << ',' << r.publish << ','
					<< r.enqueued << ',' << r.end << ',' << frequency.QuadPart << ',' << dropped << '\n';
			}
			file.close();
			return !file.fail();
		}

	private:
		std::filesystem::path path;
		std::vector<Row> rows;
		std::uint64_t dropped{};
	};
}
