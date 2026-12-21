// Teams-to-HDMIOutput-Tool - monitors and audio outputs of this computer
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "Displays.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mmdeviceapi.h>
#include <propsys.h>

#include <map>

namespace thdmi {

namespace {

std::map<std::wstring, std::wstring> monitorFriendlyNames()
{
    std::map<std::wstring, std::wstring> names;
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
        return names;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr)
        != ERROR_SUCCESS)
        return names;
    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[i].sourceInfo.adapterId;
        source.header.id = paths[i].sourceInfo.id;
        DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = paths[i].targetInfo.adapterId;
        target.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS
            && DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS && target.monitorFriendlyDeviceName[0])
            names[source.viewGdiDeviceName] = target.monitorFriendlyDeviceName;
    }
    return names;
}

BOOL CALLBACK monitorProc(HMONITOR mon, HDC, LPRECT, LPARAM param)
{
    auto* list = reinterpret_cast<std::vector<MonitorInfo>*>(param);
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi))
        return TRUE;
    MonitorInfo m;
    m.device = mi.szDevice;
    m.x = mi.rcMonitor.left;
    m.y = mi.rcMonitor.top;
    m.width = mi.rcMonitor.right - mi.rcMonitor.left;
    m.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
        m.refreshHz = int(dm.dmDisplayFrequency);
        // physical size (the monitor rect is already physical for per-monitor DPI aware processes)
        if (dm.dmPelsWidth && dm.dmPelsHeight) {
            m.width = int(dm.dmPelsWidth);
            m.height = int(dm.dmPelsHeight);
            m.x = dm.dmPosition.x;
            m.y = dm.dmPosition.y;
        }
    }
    list->push_back(m);
    return TRUE;
}

// PKEY_Device_FriendlyName
const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

} // namespace

std::vector<MonitorInfo> enumerateMonitors()
{
    std::vector<MonitorInfo> list;
    EnumDisplayMonitors(nullptr, nullptr, monitorProc, reinterpret_cast<LPARAM>(&list));
    const auto names = monitorFriendlyNames();
    for (auto& m : list) {
        auto it = names.find(m.device);
        if (it != names.end())
            m.friendlyName = it->second;
    }
    return list;
}

bool findMonitor(const std::wstring& device, MonitorInfo* out)
{
    for (const auto& m : enumerateMonitors())
        if (_wcsicmp(m.device.c_str(), device.c_str()) == 0) {
            if (out)
                *out = m;
            return true;
        }
    return false;
}

std::vector<AudioDeviceInfo> enumerateAudioOutputs()
{
    std::vector<AudioDeviceInfo> list;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&en))))
        return list;
    IMMDeviceCollection* col = nullptr;
    if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
        UINT n = 0;
        col->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* dev = nullptr;
            if (FAILED(col->Item(i, &dev)))
                continue;
            AudioDeviceInfo info;
            LPWSTR id = nullptr;
            if (SUCCEEDED(dev->GetId(&id))) {
                info.id = id;
                CoTaskMemFree(id);
            }
            IPropertyStore* props = nullptr;
            if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
                PROPVARIANT v;
                PropVariantInit(&v);
                if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR)
                    info.name = v.pwszVal;
                PropVariantClear(&v);
                props->Release();
            }
            if (info.name.empty())
                info.name = info.id;
            list.push_back(info);
            dev->Release();
        }
        col->Release();
    }
    en->Release();
    return list;
}

} // namespace thdmi
