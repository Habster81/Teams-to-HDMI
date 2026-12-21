// Teams-to-HDMIOutput-Tool - test: resource measurement (CPU, RAM, GPU counters), no window
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "../src/app/output/ResourceMonitor.h"

#include <windows.h>

#include <chrono>
#include <cstdio>

static int g_failures = 0;
#define CHECK(cond)                                                                                             \
    do {                                                                                                        \
        if (!(cond)) {                                                                                          \
            std::printf("FAILED line %d: %s\n", __LINE__, #cond);                                                \
            ++g_failures;                                                                                       \
        }                                                                                                       \
    } while (0)

int main()
{
    thdmi::ResourceMonitor monitor;
    // a "Teams" process: this process itself must not be counted twice, an unknown pid is ignored
    const std::vector<unsigned long> pids = {GetCurrentProcessId(), 4000000000ul};
    monitor.sample(pids);
    // some work so the process shows CPU time
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    volatile double x = 0;
    while (std::chrono::steady_clock::now() < until)
        x = x + 1.0;
    Sleep(800);
    const auto t0 = std::chrono::steady_clock::now();
    const thdmi::ResourceSample s = monitor.sample(pids);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("tool: cpu %.1f %% ws %.1f MB private %.1f MB gpu %.1f %% vram %.1f MB\n", s.tool.cpu,
                s.tool.workingSet / 1048576.0, s.tool.privateBytes / 1048576.0, s.tool.gpu, s.tool.gpuMemory / 1048576.0);
    std::printf("system: cpu %.0f %% ram %.1f / %.1f GB gpu %.0f %% vram %.2f / %.2f GB counters %d\n", s.systemCpu,
                s.ramUsed / 1073741824.0, s.ramTotal / 1073741824.0, s.systemGpu, s.gpuMemoryUsed / 1073741824.0,
                s.gpuMemoryTotal / 1073741824.0, int(s.gpuCounters));
    std::printf("one full sample took %.2f ms\n", ms);
    CHECK(s.tool.valid);
    CHECK(s.tool.cpu > 0 && s.tool.cpu <= 100);
    CHECK(s.tool.workingSet > 0 && s.tool.privateBytes > 0);
    CHECK(s.teamsProcesses == 0 && !s.teams.valid);
    CHECK(s.ramTotal > 0 && s.ramUsed > 0 && s.ramUsed <= s.ramTotal);
    CHECK(s.systemCpu >= 0 && s.systemCpu <= 100);
    if (s.gpuCounters)
        CHECK(s.systemGpu >= 0 && s.systemGpu <= 100);
    monitor.suspend();
    const thdmi::ResourceSample light = monitor.sampleLight(pids);
    CHECK(light.tool.valid && !light.gpuCounters);
    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "OK", g_failures);
    return g_failures ? 1 : 0;
}
