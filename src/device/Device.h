// Teams-to-HDMIOutput-Tool - virtual DeckLink output device (loaded into the Teams process)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "DeckLinkAPI.h"

#include <atomic>
#include <string>
#include <vector>

namespace thdmi {

extern std::atomic<long> g_objects; // live COM objects (DllCanUnloadNow)
extern std::atomic<long> g_locks;
extern HMODULE g_module;

struct DeviceInfo {
    int index = 1; // 1-based, matches the output in the program
    std::wstring name;
};
std::vector<DeviceInfo> loadDevices();

// Creates the object behind one of the registered CLSIDs.
HRESULT createObject(REFCLSID clsid, REFIID riid, void** ppv);

// All CLSIDs this DLL registers (current and older SDK versions of the iterator/discovery).
struct ClassEntry {
    const CLSID* clsid;
    const wchar_t* name;
};
const std::vector<ClassEntry>& registeredClasses();

} // namespace thdmi
