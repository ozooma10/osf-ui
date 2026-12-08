#include "Processes.h"
#include "PhaseSampler.h"
#include "PhasePings.h"
#include "TransitionMemory.h"
#include <atomic>
#include <iostream>

namespace {
using Handle = bench::ProcessHandle;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Child {
    Handle process;
    DWORD pid;
};

Child Launch(const std::wstring& self, const std::wstring& args, std::initializer_list<HANDLE> jobs, bool inherit = false) {
    auto command = L"\"" + self + L"\" " + args;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    Require(CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, inherit, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                           nullptr, nullptr, &startup, &child), "launch fixture process");
    Handle thread(child.hThread, CloseHandle);
    Child result{Handle(child.hProcess, CloseHandle),child.dwProcessId};
    for (HANDLE job : jobs) {
        if (!AssignProcessToJobObject(job, child.hProcess)) {
            TerminateProcess(child.hProcess, 1);
            throw std::runtime_error("assign fixture job");
        }
    }
    Require(ResumeThread(thread.get()) != DWORD(-1), "resume fixture process");
    return result;
}

double Now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void TestBlockedSampler() {
    struct State {
        std::promise<void> entered, ack;
        std::atomic_bool mta{}, finished{}, destroyedAfterSample{};
        std::atomic<DWORD> workerId{};
    } state;
    struct BlockedCounters {
        State& state;
        ~BlockedCounters(){state.destroyedAfterSample=state.finished.load();}
        nlohmann::json Sample(double*, double*) {
            APTTYPE type{}; APTTYPEQUALIFIER qualifier{};
            state.mta=SUCCEEDED(CoGetApartmentType(&type,&qualifier)) && type==APTTYPE_MTA;
            state.workerId=GetCurrentThreadId();
            state.entered.set_value();
            state.ack.get_future().wait();
            state.finished=true;
            return {};
        }
    };
    bool pendingWhileBlocked=false, rejectedOverlap=false;
    {
        BlockedCounters counters{state};
        bench::PhaseSampler sample(counters,false);
        sample.Start();
        state.entered.get_future().wait();
        pendingWhileBlocked=sample.Pending() && !sample.Ready() && !state.finished;
        try{sample.Start();}
        catch(const std::logic_error&){rejectedOverlap=true;}
        // Only the caller can acknowledge this work and let the worker finish.
        state.ack.set_value();
        // Skip Take() to exercise teardown during an early exit from a phase.
    }
    Require(pendingWhileBlocked && rejectedOverlap && state.mta && state.workerId!=GetCurrentThreadId() &&
            state.destroyedAfterSample, "sampling blocked acknowledgement, overlapped, or outlived its source");
}

void TestPhasePings() {
    bench::PhasePings pings;
    pings.Send(10,1); pings.Send(11,1.5); pings.Send(12,1.75);
    Require(pings.gaps.size()==2 && pings.gaps.front().id==11 && pings.longestGapMs==500,
            "a stalled benchmark sender was counted as ordinary 10 Hz traffic");
    Require(pings.Receive(10,1.25,2,250.0) && pings.Receive(11,2.5,2,250.0), "lost an in-window send");
    Require(pings.slow.size()==1 && pings.slow[0].id==11 && pings.slow[0].sent==1.5 &&
        pings.slow[0].received==2.5, "slow-reply record lost the original send, receipt, or strict threshold");
    Require(!pings.Receive(11,3,2) && !pings.Receive(9,3,2), "counted a duplicate or previous-phase reply");
    Require(pings.sent==3 && pings.pending.size()==1 && pings.pending.contains(12) && pings.late==1 &&
            pings.elapsedMs==std::vector<double>{250,1000}, "late or missing ping silently improved RTT evidence");
}

void Test(const std::wstring& self) {
    TestBlockedSampler();
    TestPhasePings();
    Handle cleanup(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    Handle measured(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    Handle sandbox(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    Require(cleanup && measured && sandbox && SetInformationJobObject(cleanup.get(), JobObjectExtendedLimitInformation,
                                                                      &limits, sizeof(limits)), "create fixture jobs");
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable),nullptr,TRUE};
    HANDLE pipeRead{}, pipeWrite{};
    Require(CreatePipe(&pipeRead, &pipeWrite, &inheritable, 0), "create child PID pipe");
    Handle read(pipeRead, CloseHandle), write(pipeWrite, CloseHandle);
    Require(SetHandleInformation(read.get(), HANDLE_FLAG_INHERIT, 0), "set read handle private");
    auto host = Launch(self, L"--ancestor " + std::to_wstring(reinterpret_cast<uintptr_t>(write.get())), {cleanup.get()}, true);
    write.reset();
    DWORD outside{}, bytes{};
    Require(ReadFile(read.get(), &outside, sizeof(outside), &bytes, nullptr) && bytes == sizeof(outside), "read unowned child PID");
    // The existing child has the real host's PID as its parent, but predates the measured job.
    Require(AssignProcessToJobObject(measured.get(), host.process.get()), "assign host after old child starts");
    Require(!bench::OpenJobProcess(measured.get(), outside), "a preexisting child leaked into the measured job");
    const auto browser = Launch(self, L"--worker", {cleanup.get(), measured.get()});
    const auto gpu = Launch(self, L"--worker --type=gpu-process", {cleanup.get(), measured.get(), sandbox.get()});

    bench::Processes primary;
    primary.job = measured.get();
    primary.root = host.pid;
    bench::PhaseSampler background(primary,false);
    background.Start();
    auto snapshot=background.Take();
    Require(snapshot.begin<=snapshot.discovered && snapshot.discovered<=snapshot.processCounters &&
            snapshot.processCounters<=snapshot.end, "sample stages are out of order");
    auto initial=std::move(snapshot.counters);
    Require(initial.at("processes").get<int>() >= 3 && primary.roles.at(host.pid) == "host" &&
            primary.roles.at(browser.pid) == "browser" && primary.roles.at(gpu.pid) == "gpu-process" &&
            !primary.roles.contains(outside), "primary sampler misattributed host, browser, nested GPU or unrelated child");

    bench::TransitionMemory trace(measured.get());
    const double warmup = Now();
    auto renderer = Launch(self, L"--worker --type=renderer", {cleanup.get(), measured.get(), sandbox.get()});
    bench::PhaseSampler inlineSample(primary,true);
    inlineSample.Start();
    inlineSample.Take();
    Require(primary.roles.at(renderer.pid) == "renderer", "primary sampler missed a new renderer");
    Sleep(850); // Three membership refreshes while this worker holds a 64 MiB commitment.
    Require(TerminateProcess(renderer.process.get(), 0) && WaitForSingleObject(renderer.process.get(), 5000) == WAIT_OBJECT_0,
            "release transient renderer");
    const double steady = Now();
    Sleep(300);
    const auto atEnd = primary.Sample();
    const auto result = trace.Finish(warmup, steady, Now(), primary.roles);
    Require(!atEnd.at("per_process").at(std::to_string(renderer.pid)).contains("private_commit_mib"),
            "exited renderer affected live process accounting");
    const auto& peaks = result.at("peaks");
    const auto& during = peaks.at("warmup").at("per_process");
    const auto& before = peaks.at("transition").at("per_process");
    const auto& after = peaks.at("steady").at("per_process");
    Require(before.contains(std::to_string(gpu.pid)) && !before.contains(std::to_string(renderer.pid)) &&
            after.contains(std::to_string(gpu.pid)) && !after.contains(std::to_string(renderer.pid)) &&
            !before.contains(std::to_string(outside)) && !during.contains(std::to_string(outside)) && !after.contains(std::to_string(outside)) &&
            during.at(std::to_string(renderer.pid)).at("role") == "renderer" &&
            during.at(std::to_string(renderer.pid)).at("private_commit_mib").get<double>() >= 64 &&
            peaks.at("phase").at("private_commit_mib") == peaks.at("warmup").at("private_commit_mib"),
            "high-frequency sample lost the temporary allocation or included an unrelated process");
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc > 1 && std::wstring_view(argv[1]) == L"--ancestor") {
            const auto oldChild = Launch(argv[0], L"--worker --type=gpu-process", {});
            Handle writer(reinterpret_cast<HANDLE>(std::stoull(argv[2])), CloseHandle);
            DWORD written{};
            Require(WriteFile(writer.get(), &oldChild.pid, sizeof(oldChild.pid), &written, nullptr) && written == sizeof(oldChild.pid),
                    "report unowned PID");
            writer.reset();
            Sleep(30000);
        } else if (argc > 1) {
            if (argc == 3 && std::wstring_view(argv[2]) == L"--type=renderer")
                Require(VirtualAlloc(nullptr, 64 * 1024 * 1024, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE), "commit renderer memory");
            Sleep(30000);
        } else {
            Require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "initialize COM");
            Test(argv[0]);
            CoUninitialize();
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
