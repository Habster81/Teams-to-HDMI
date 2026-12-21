// Teams-to-HDMIOutput-Tool - monitors and audio outputs of this computer
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <string>
#include <vector>

namespace thdmi {

struct MonitorInfo {
    std::wstring device;       // GDI name, e.g. \\.\DISPLAY2 (stable while the cabling stays the same)
    std::wstring friendlyName; // e.g. "DELL U2720Q"
    int x = 0, y = 0, width = 0, height = 0; // physical pixels, virtual desktop coordinates
    int refreshHz = 0;
    bool primary = false;
};

struct AudioDeviceInfo {
    std::wstring id;   // endpoint id
    std::wstring name; // friendly name
};

std::vector<MonitorInfo> enumerateMonitors();
bool findMonitor(const std::wstring& device, MonitorInfo* out);
std::vector<AudioDeviceInfo> enumerateAudioOutputs(); // needs COM on the calling thread

} // namespace thdmi
