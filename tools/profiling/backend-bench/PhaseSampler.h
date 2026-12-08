#pragma once
#include "Processes.h"
#include <future>

namespace bench {
struct PhaseSample {
    nlohmann::json counters;
    double begin{}, discovered{}, processCounters{}, end{};
};

// Give each phase a single outstanding sample. Destruction joins the worker
// before the enclosing Bench can release its job, WMI proxy or PDH query.
template<class CounterSource> class PhaseSampler {
public:
    PhaseSampler(CounterSource& counters, bool synchronous) : counters_(counters), synchronous_(synchronous) {}
    PhaseSampler(const PhaseSampler&)=delete;
    PhaseSampler& operator=(const PhaseSampler&)=delete;
    bool Pending() const {return task_.valid();}
    bool Ready() const {return task_.wait_for(std::chrono::seconds(0))!=std::future_status::timeout;}
    PhaseSample Take() {return task_.get();}
    void Start() {
        if(Pending())throw std::logic_error("A process sample is already pending");
        task_=std::async(synchronous_ ? std::launch::deferred : std::launch::async, [&counters=counters_] {
            const auto hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
            if(FAILED(hr))throw std::runtime_error("Process sampler cannot enter the COM MTA");
            struct Apartment { ~Apartment(){CoUninitialize();} } apartment;
            PhaseSample s;
            s.begin=ProcessSampleClock();
            s.counters=counters.Sample(&s.discovered,&s.processCounters);
            s.end=ProcessSampleClock();
            return s;
        });
    }
private:
    CounterSource& counters_;
    bool synchronous_;
    std::future<PhaseSample> task_;
};
}
