#pragma once

#include <Windows.h>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bench {
using ProcessHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

// The owning job includes nested sandbox jobs and excludes unrelated processes whose
// historical parent PID Windows has since reassigned to a live benchmark process.
class JobProcesses {
    std::vector<ULONG_PTR> buffer_ = std::vector<ULONG_PTR>(32);
public:
    std::span<const ULONG_PTR> Read(HANDLE job) {
        for (;;) {
            auto* list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buffer_.data());
            if (QueryInformationJobObject(job, JobObjectBasicProcessIdList, list,
                                          static_cast<DWORD>(buffer_.size() * sizeof(ULONG_PTR)), nullptr)) {
                if (list->NumberOfProcessIdsInList == list->NumberOfAssignedProcesses)
                    return {list->ProcessIdList, list->NumberOfProcessIdsInList};
            } else if (const DWORD error = GetLastError(); error != ERROR_MORE_DATA) {
                throw std::runtime_error("read benchmark job PIDs: " + std::to_string(error));
            }
            buffer_.resize(buffer_.size() * 2);
        }
    }
};

inline ProcessHandle OpenJobProcess(HANDLE job, DWORD pid) {
    ProcessHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid), CloseHandle);
    BOOL inJob{};
    if (process && (!IsProcessInJob(process.get(), job, &inJob) || !inJob)) process.reset();
    return process;
}
}
