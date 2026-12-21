// Teams-to-HDMIOutput-Tool - resource usage (CPU, RAM, GPU, video memory)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
//
// CPU and RAM come from the process and system times (GetProcessTimes, GetSystemTimes,
// GetProcessMemoryInfo, GlobalMemoryStatusEx). GPU load and video memory come from the Windows GPU
// performance counters (pdh.dll, the same source as the Task Manager); one query holds all of them
// and is only open while the display needs it.
#include "ResourceMonitor.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>

#include <algorithm>
#include <cwchar>
#include <map>
#include <mutex>

namespace thdmi {

namespace {

ULONGLONG ft(const FILETIME& f) { return (ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

int cpuCount()
{
    static const int n = [] {
        const DWORD c = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        return c ? int(c) : 1;
    }();
    return n;
}

// "pid_1234_luid_..." -> 1234
unsigned long pidOfInstance(const wchar_t* name)
{
    const wchar_t* p = wcsstr(name, L"pid_");
    return p ? wcstoul(p + 4, nullptr, 10) : 0;
}

} // namespace

double systemCpuLoad()
{
    static std::mutex mutex;
    static ULONGLONG lastTick = 0, idle0 = 0, kernel0 = 0, user0 = 0;
    static double load = 0;
    std::lock_guard<std::mutex> lock(mutex);
    const ULONGLONG tick = GetTickCount64();
    if (lastTick && tick - lastTick < 900)
        return load; // measured less than a second ago: shared result
    FILETIME idle, kernel, user;
    if (!GetSystemTimes(&idle, &kernel, &user))
        return load;
    const ULONGLONG i = ft(idle), k = ft(kernel), u = ft(user);
    if (lastTick) {
        const ULONGLONG total = (k - kernel0) + (u - user0); // kernel time includes idle time
        if (total > 0)
            load = std::clamp(100.0 * double(total - (i - idle0)) / double(total), 0.0, 100.0);
    }
    idle0 = i;
    kernel0 = k;
    user0 = u;
    lastTick = tick;
    return load;
}

struct ResourceMonitor::Impl {
    struct CpuPrev {
        ULONGLONG cpu = 0;
        ULONGLONG wall = 0;
    };
    std::map<unsigned long, CpuPrev> prev;
    // GPU counters
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER engine = nullptr, procDedicated = nullptr, procShared = nullptr, adDedicated = nullptr,
                 adShared = nullptr;
    bool pdhFailed = false;
    int collected = 0;
    std::vector<unsigned char> buffer; // reused for the counter arrays
    // adapter with the most video memory
    bool adapterRead = false;
    uint64_t dedicatedTotal = 0, sharedTotal = 0;

    ~Impl() { closeQuery(); }

    void closeQuery()
    {
        if (query)
            PdhCloseQuery(query);
        query = nullptr;
        engine = procDedicated = procShared = adDedicated = adShared = nullptr;
        collected = 0;
        buffer.clear();
        buffer.shrink_to_fit();
    }

    bool openQuery()
    {
        if (query)
            return true;
        if (pdhFailed || PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) {
            pdhFailed = true;
            query = nullptr;
            return false;
        }
        // English names: work on every display language of Windows
        const bool ok = PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &engine) == ERROR_SUCCESS;
        PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &procDedicated);
        PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Shared Usage", 0, &procShared);
        PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &adDedicated);
        PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &adShared);
        if (!ok) {
            pdhFailed = true; // no GPU counters on this system (old driver, counters disabled)
            closeQuery();
            return false;
        }
        return true;
    }

    // calls f(instance name, value) for every instance of a wildcard counter
    template <class F>
    void forEach(PDH_HCOUNTER c, F f)
    {
        if (!c)
            return;
        DWORD size = DWORD(buffer.size()), count = 0;
        PDH_STATUS s = PdhGetFormattedCounterArrayW(
            c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count,
            buffer.empty() ? nullptr : reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data()));
        if (s == PDH_STATUS(PDH_MORE_DATA)) {
            buffer.resize(size + 4096);
            size = DWORD(buffer.size());
            s = PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count,
                                             reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data()));
        }
        if (s != ERROR_SUCCESS)
            return;
        const auto* items = reinterpret_cast<const PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        for (DWORD i = 0; i < count; ++i)
            if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)
                f(items[i].szName, items[i].FmtValue.doubleValue);
    }

    void readAdapter()
    {
        if (adapterRead)
            return;
        adapterRead = true;
        IDXGIFactory1* factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
            return;
        IDXGIAdapter1* a = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 d;
            if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                && d.DedicatedVideoMemory + d.SharedSystemMemory > dedicatedTotal + sharedTotal) {
                dedicatedTotal = d.DedicatedVideoMemory;
                sharedTotal = d.SharedSystemMemory;
            }
            a->Release();
        }
        factory->Release();
    }


    ProcessUsage process(unsigned long pid, ULONGLONG wall)
    {
        ProcessUsage u;
        const bool self = pid == GetCurrentProcessId();
        HANDLE h = self ? GetCurrentProcess() : OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h)
            return u;
        FILETIME c, e, k, us;
        if (GetProcessTimes(h, &c, &e, &k, &us)) {
            const ULONGLONG cpu = ft(k) + ft(us);
            CpuPrev& p = prev[pid];
            if (p.wall && wall > p.wall && cpu >= p.cpu)
                u.cpu = std::clamp(100.0 * double(cpu - p.cpu) / (double(wall - p.wall) * cpuCount()), 0.0, 100.0);
            p.cpu = cpu;
            p.wall = wall;
            u.valid = true;
        }
        PROCESS_MEMORY_COUNTERS_EX m = {};
        m.cb = sizeof(m);
        if (GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof(m))) {
            u.workingSet = m.WorkingSetSize;
            u.privateBytes = m.PrivateUsage;
        }
        if (!self)
            CloseHandle(h);
        return u;
    }

    ResourceSample sample(const std::vector<unsigned long>& teamsPids, bool gpu)
    {
        ResourceSample s;
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        const ULONGLONG wall = ft(now);
        const unsigned long self = GetCurrentProcessId();
        s.tool = process(self, wall);
        std::vector<unsigned long> pids;
        for (unsigned long pid : teamsPids)
            if (pid && pid != self && std::find(pids.begin(), pids.end(), pid) == pids.end())
                pids.push_back(pid);
        for (unsigned long pid : pids) {
            const ProcessUsage u = process(pid, wall);
            if (!u.valid)
                continue;
            ++s.teamsProcesses;
            s.teams.valid = true;
            s.teams.cpu += u.cpu;
            s.teams.workingSet += u.workingSet;
            s.teams.privateBytes += u.privateBytes;
        }
        // forget processes that are gone
        for (auto it = prev.begin(); it != prev.end();)
            it = (it->first == self || std::find(pids.begin(), pids.end(), it->first) != pids.end()) ? std::next(it)
                                                                                                   : prev.erase(it);
        s.systemCpu = systemCpuLoad();
        MEMORYSTATUSEX ms = {};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            s.ramTotal = ms.ullTotalPhys;
            s.ramUsed = ms.ullTotalPhys - ms.ullAvailPhys;
        }
        if (!gpu || !openQuery())
            return s;
        readAdapter();
        if (PdhCollectQueryData(query) != ERROR_SUCCESS)
            return s;
        if (++collected < 2)
            return s; // utilisation is a rate: it needs two collections
        s.gpuCounters = true;
        double total = 0, tool = 0, teams = 0;
        forEach(engine, [&](const wchar_t* name, double v) {
            if (!wcsstr(name, L"engtype_3D"))
                return;
            total += v;
            const unsigned long pid = pidOfInstance(name);
            if (pid == self)
                tool += v;
            else if (std::find(pids.begin(), pids.end(), pid) != pids.end())
                teams += v;
        });
        s.systemGpu = std::min(100.0, total);
        s.tool.gpu = std::min(100.0, tool);
        if (s.teams.valid)
            s.teams.gpu = std::min(100.0, teams);
        // GPU memory as in the Task Manager: dedicated + shared (integrated graphics use shared memory only)
        const auto procMemory = [&](const wchar_t* name, double v) {
            const unsigned long pid = pidOfInstance(name);
            if (pid == self)
                s.tool.gpuMemory += uint64_t(v);
            else if (std::find(pids.begin(), pids.end(), pid) != pids.end())
                s.teams.gpuMemory += uint64_t(v);
        };
        forEach(procDedicated, procMemory);
        forEach(procShared, procMemory);
        double used = 0;
        forEach(adDedicated, [&](const wchar_t*, double v) { used += v; });
        forEach(adShared, [&](const wchar_t*, double v) { used += v; });
        s.gpuMemoryUsed = uint64_t(used);
        s.gpuMemoryTotal = dedicatedTotal + sharedTotal;
        return s;
    }
};

ResourceMonitor::ResourceMonitor() : d(std::make_unique<Impl>()) {}
ResourceMonitor::~ResourceMonitor() = default;

ResourceSample ResourceMonitor::sample(const std::vector<unsigned long>& teamsPids) { return d->sample(teamsPids, true); }

ResourceSample ResourceMonitor::sampleLight(const std::vector<unsigned long>& teamsPids)
{
    return d->sample(teamsPids, false);
}

void ResourceMonitor::suspend() { d->closeQuery(); }

} // namespace thdmi
