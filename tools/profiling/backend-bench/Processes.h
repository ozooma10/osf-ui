#pragma once
#include "JobProcesses.h"
#include <Psapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <shellapi.h>
#include <wbemidl.h>
#include <wrl/client.h>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <chrono>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

namespace bench {
inline double ProcessSampleClock() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline UINT64 FileTicks(FILETIME t) { return (static_cast<UINT64>(t.dwHighDateTime)<<32)|t.dwLowDateTime; }

struct Processes {
    using json = nlohmann::json;
    HANDLE job{};
    DWORD root{};
    JobProcesses membership;
    std::map<DWORD,HANDLE> handles;
    std::map<DWORD,std::string> roles;
    Microsoft::WRL::ComPtr<IWbemServices> wmi;
    PDH_HQUERY query{}; PDH_HCOUNTER gpu{};
    Processes(){
        if(PdhOpenQueryW(nullptr,0,&query)==ERROR_SUCCESS){if(PdhAddEnglishCounterW(query,L"\\GPU Engine(*)\\Utilization Percentage",0,&gpu)!=ERROR_SUCCESS)gpu=nullptr;PdhCollectQueryData(query);}
        Microsoft::WRL::ComPtr<IWbemLocator> locator;
        if(FAILED(CoCreateInstance(__uuidof(WbemLocator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&locator))))return;
        BSTR ns=SysAllocString(L"ROOT\\CIMV2");
        if(!ns)return;
        const auto connected=locator->ConnectServer(ns,nullptr,nullptr,nullptr,WBEM_FLAG_CONNECT_USE_MAX_WAIT,nullptr,nullptr,&wmi);
        SysFreeString(ns);
        if(FAILED(connected)||FAILED(CoSetProxyBlanket(wmi.Get(),RPC_C_AUTHN_WINNT,RPC_C_AUTHZ_NONE,nullptr,
            RPC_C_AUTHN_LEVEL_CALL,RPC_C_IMP_LEVEL_IMPERSONATE,nullptr,EOAC_NONE)))wmi.Reset();
    }
    ~Processes(){for(auto [id,h]:handles)CloseHandle(h);if(query)PdhCloseQuery(query);}
    const char* ProcessRole(DWORD pid, HANDLE process) const {
        if (pid == root) return "host";
        std::wstring path(32768, L'\0');
        DWORD length = static_cast<DWORD>(path.size());
        if (!QueryFullProcessImageNameW(process, 0, path.data(), &length)) return "unknown";
        path.resize(length);
        const auto name = std::filesystem::path(path).filename().wstring();
        if (_wcsicmp(name.c_str(), L"msedgewebview2.exe") && _wcsicmp(name.c_str(), L"osfui_cef_host.exe"))
            return "other";
        if (!wmi) return "unknown";
        const auto objectPath = L"Win32_Process.Handle=\"" + std::to_wstring(pid) + L"\"";
        BSTR key = SysAllocString(objectPath.c_str());
        if (!key) return "unknown";
        Microsoft::WRL::ComPtr<IWbemClassObject> row;
        const auto queried = wmi->GetObject(key, 0, nullptr, &row, nullptr);
        SysFreeString(key);
        if (FAILED(queried) || !row) return "unknown";
        VARIANT command{};
        const char* role = "unknown";
        if (SUCCEEDED(row->Get(L"CommandLine", 0, &command, nullptr, nullptr)) &&
            command.vt == VT_BSTR && SysStringLen(command.bstrVal) != 0) {
            int argc{};
            if (auto argv = CommandLineToArgvW(command.bstrVal, &argc)) {
                role = "browser";
                for (int i = 1; i < argc; ++i) {
                    const std::wstring_view arg(argv[i]);
                    if (!arg.starts_with(L"--type=")) continue;
                    const auto type = arg.substr(7);
                    if (type == L"gpu-process") role = "gpu-process";
                    else if (type == L"renderer") role = "renderer";
                    else if (type == L"utility") role = "utility";
                    else if (type == L"crashpad-handler") role = "crashpad-handler";
                    else role = "other";
                    break;
                }
                LocalFree(argv);
            }
        }
        VariantClear(&command);
        return role;
    }
    void Discover() {
        for (const auto value : membership.Read(job)) {
            const auto id = static_cast<DWORD>(value);
            if (handles.contains(id)) continue;
            auto process = OpenJobProcess(job, id);
            if (!process) continue;
            roles.emplace(id, ProcessRole(id, process.get()));
            handles.emplace(id, process.get());
            process.release();
        }
    }
    json Sample(double* discovered=nullptr,double* processCounters=nullptr){
        Discover();
        if(discovered)*discovered=ProcessSampleClock();
        double cpu=0,rootCpu=0,commit=0,working=0;UINT live=0;json perProcess=json::object();
        for(auto [id,h]:handles){perProcess[std::to_string(id)]["role"]=roles.at(id);FILETIME create{},exit{},kernel{},user{};if(GetProcessTimes(h,&create,&exit,&kernel,&user)){const auto seconds=(FileTicks(kernel)+FileTicks(user))/1e7;cpu+=seconds;if(id==root)rootCpu=seconds;perProcess[std::to_string(id)]["cpu_seconds"]=seconds;}
            if(WaitForSingleObject(h,0)==WAIT_TIMEOUT){live++;PROCESS_MEMORY_COUNTERS_EX m{};if(GetProcessMemoryInfo(h,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m),sizeof(m))){commit+=m.PrivateUsage;working+=m.WorkingSetSize;perProcess[std::to_string(id)]["private_commit_mib"]=m.PrivateUsage/1048576.0;perProcess[std::to_string(id)]["working_set_mib"]=m.WorkingSetSize/1048576.0;}}}
        if(processCounters)*processCounters=ProcessSampleClock();
        double gpuTotal=0;bool gpuValid=false;
        if(gpu&&PdhCollectQueryData(query)==ERROR_SUCCESS){DWORD bytes=0,count=0;if(PdhGetFormattedCounterArrayW(gpu,PDH_FMT_DOUBLE|PDH_FMT_NOCAP100,&bytes,&count,nullptr)==PDH_MORE_DATA){
            std::vector<unsigned char> memory(bytes);auto data=reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(memory.data());
            if(PdhGetFormattedCounterArrayW(gpu,PDH_FMT_DOUBLE|PDH_FMT_NOCAP100,&bytes,&count,data)==ERROR_SUCCESS){for(DWORD i=0;i<count;i++){
                DWORD pid=0;if(swscanf_s(data[i].szName,L"pid_%lu_",&pid)==1&&handles.contains(pid)&&data[i].FmtValue.CStatus==PDH_CSTATUS_VALID_DATA){gpuTotal+=data[i].FmtValue.doubleValue;gpuValid=true;}
            }}}}
        return {{"cpu_seconds",cpu},{"root_cpu_seconds",rootCpu},{"per_process",perProcess},{"private_commit_mib",commit/1048576},{"working_set_mib",working/1048576},{"processes",live},{"gpu_engine_sum_percent",gpuValid?json(gpuTotal):json(nullptr)}};
    }
};
}
