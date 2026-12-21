// Teams-to-HDMIOutput-Tool - resource usage of the tool, of the Teams processes with virtual devices
// and of the whole system (CPU, RAM, GPU, video memory)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace thdmi {

// System CPU load in percent (all cores), measured at most once per second and shared by all
// callers (load balancer of every output, resource display): nothing is measured twice.
double systemCpuLoad();

struct ProcessUsage {
    bool valid = false;
    double cpu = 0;            // percent of the whole machine (all cores)
    uint64_t workingSet = 0;   // bytes
    uint64_t privateBytes = 0; // bytes
    double gpu = -1;           // percent of the 3D engine, -1 = not available
    uint64_t gpuMemory = 0;    // video memory (dedicated + shared), bytes
};

struct ResourceSample {
    ProcessUsage tool;
    ProcessUsage teams;          // all Teams processes that have one of our virtual devices enabled
    int teamsProcesses = 0;
    uint64_t sharedMemory = 0;   // committed shared memory of the virtual devices (frames + audio)
    double renderGpu = 0;        // GPU busy percent of the outputs from their own timestamp queries (filled by the caller)
    double systemCpu = 0;
    uint64_t ramUsed = 0, ramTotal = 0;
    double systemGpu = -1;       // percent, -1 = not available
    uint64_t gpuMemoryUsed = 0, gpuMemoryTotal = 0;
    bool gpuCounters = false;    // Windows GPU performance counters available
};

class ResourceMonitor {
public:
    ResourceMonitor();
    ~ResourceMonitor();
    ResourceMonitor(const ResourceMonitor&) = delete;
    ResourceMonitor& operator=(const ResourceMonitor&) = delete;

    // full sample (GPU counters included); call about once per second
    ResourceSample sample(const std::vector<unsigned long>& teamsPids);
    // cheap sample without the GPU counters (for the tray tooltip while the window is hidden)
    ResourceSample sampleLight(const std::vector<unsigned long>& teamsPids);
    // releases the GPU counters (window hidden: nothing is queried)
    void suspend();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace thdmi
