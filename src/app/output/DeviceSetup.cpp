// Teams-to-HDMIOutput-Tool - registry: devices offered to Teams, registration state, autostart
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "DeviceSetup.h"

#include "../../common/SharedProtocol.h"

#include <shellapi.h>
#include <shlobj.h>

namespace thdmi {

namespace {
// CLSID_CDeckLinkIterator of the DeckLink SDK 12
constexpr const wchar_t* kIteratorKey =
    L"Software\\Classes\\CLSID\\{BA6C6F44-6DA5-4DCE-94AA-EE2D1372A676}\\InprocServer32";
constexpr const wchar_t* kChainKey = L"Software\\Habster\\Teams-to-HDMIOutput-Tool\\Chain";
constexpr const wchar_t* kIteratorId = L"{BA6C6F44-6DA5-4DCE-94AA-EE2D1372A676}";
constexpr const wchar_t* kDeviceDll = L"TeamsHdmiOutputDevice.dll";
constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValue = L"Teams-to-HDMIOutput-Tool";
} // namespace

RegistrationInfo registrationInfo()
{
    RegistrationInfo info;
    wchar_t path[MAX_PATH] = L"";
    DWORD size = sizeof(path);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kIteratorKey, nullptr, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, path,
                     &size)
        != ERROR_SUCCESS)
        return info;
    info.path = path;
    std::wstring lower(path);
    for (auto& c : lower)
        c = wchar_t(towlower(c));
    info.state = lower.find(L"teamshdmioutputdevice") != std::wstring::npos ? Registration::Registered
                                                                           : Registration::OtherDriver;
    if (info.state == Registration::Registered) {
        wchar_t chained[MAX_PATH] = L"";
        size = sizeof(chained);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, kChainKey, kIteratorId, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr,
                         chained, &size)
                == ERROR_SUCCESS
            && GetFileAttributesW(chained) != INVALID_FILE_ATTRIBUTES)
            info.desktopVideo = chained;
    }
    return info;
}

bool reactivateDevice()
{
    wchar_t exe[MAX_PATH] = L"";
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    dir = dir.substr(0, dir.find_last_of(L'\\'));
    const std::wstring dll = dir + L"\\" + kDeviceDll;
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;
    const std::wstring params = L"/s \"" + dll + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = L"regsvr32.exe";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess)
        return false;
    WaitForSingleObject(sei.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    return code == 0;
}

void writeDeviceList(const std::vector<std::wstring>& names, const std::wstring& formats, bool logging)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, shm::kRegKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
        != ERROR_SUCCESS)
        return;
    const DWORD count = DWORD(names.size());
    RegSetValueExW(key, L"Count", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&count), sizeof(count));
    for (size_t i = 0; i < size_t(shm::kMaxDevices); ++i) {
        const std::wstring value = L"Name" + std::to_wstring(i + 1);
        if (i < names.size())
            RegSetValueExW(key, value.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(names[i].c_str()),
                           DWORD((names[i].size() + 1) * sizeof(wchar_t)));
        else
            RegDeleteValueW(key, value.c_str());
    }
    RegSetValueExW(key, L"Formats", 0, REG_SZ, reinterpret_cast<const BYTE*>(formats.c_str()),
                   DWORD((formats.size() + 1) * sizeof(wchar_t)));
    const DWORD log = logging ? 1 : 0;
    RegSetValueExW(key, L"Logging", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&log), sizeof(log));
    RegCloseKey(key);
}

bool autostartEnabled()
{
    DWORD size = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, &size)
           == ERROR_SUCCESS;
}

bool setAutostart(bool on, const std::wstring& exePath)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return false;
    LSTATUS st;
    if (on) {
        const std::wstring cmd = L"\"" + exePath + L"\" --minimized";
        st = RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                            DWORD((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(key, kRunValue);
        if (st == ERROR_FILE_NOT_FOUND)
            st = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

std::wstring logFolder()
{
    PWSTR programData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &programData))) {
        dir = std::wstring(programData) + L"\\" + shm::kLogDir;
        CoTaskMemFree(programData);
    }
    return dir;
}

} // namespace thdmi
