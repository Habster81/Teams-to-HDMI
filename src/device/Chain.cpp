// Teams-to-HDMIOutput-Tool - pass-through to an installed Blackmagic Desktop Video driver
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "Chain.h"

#include "Log.h"

#include <objbase.h> // StringFromGUID2, IClassFactory (not pulled in with WIN32_LEAN_AND_MEAN)

#include <cwctype>
#include <map>
#include <mutex>

namespace thdmi {

namespace {

using GetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);

std::wstring guidString(const GUID& g)
{
    wchar_t buf[64];
    StringFromGUID2(g, buf, 64);
    return buf;
}

std::wstring lower(std::wstring s)
{
    for (auto& c : s)
        c = wchar_t(towlower(c));
    return s;
}

std::mutex g_mutex;
std::map<std::wstring, HMODULE> g_modules; // lower-case path -> loaded driver (never freed)

} // namespace

std::wstring chainedPath(REFCLSID clsid)
{
    wchar_t buf[MAX_PATH] = L"";
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kChainKey, guidString(clsid).c_str(), RRF_RT_REG_SZ, nullptr, buf, &size)
        != ERROR_SUCCESS)
        return {};
    return buf;
}

HRESULT chainCreate(REFCLSID clsid, REFIID riid, void** ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = nullptr;
    const std::wstring path = chainedPath(clsid);
    if (path.empty())
        return CLASS_E_CLASSNOTAVAILABLE;
    HMODULE module = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto it = g_modules.find(lower(path));
        if (it != g_modules.end()) {
            module = it->second;
        } else {
            module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            if (!module) {
                logRated("chainload", "Chain: cannot load %s (error %lu)", narrow(path.c_str()).c_str(),
                         GetLastError());
                return CLASS_E_CLASSNOTAVAILABLE;
            }
            logf("Chain: loaded original driver %s", narrow(path.c_str()).c_str());
            g_modules[lower(path)] = module;
        }
    }
    auto getClassObject = reinterpret_cast<GetClassObjectFn>(reinterpret_cast<void*>(GetProcAddress(module, "DllGetClassObject")));
    if (!getClassObject)
        return CLASS_E_CLASSNOTAVAILABLE;
    IClassFactory* factory = nullptr;
    HRESULT hr = getClassObject(clsid, IID_IClassFactory, reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) {
        logRated("chainfactory", "Chain: DllGetClassObject %s -> 0x%08lx", guidName(clsid).c_str(), hr);
        return FAILED(hr) ? hr : E_FAIL;
    }
    hr = factory->CreateInstance(nullptr, riid, ppv);
    factory->Release();
    logRated("chaincreate", "Chain: CreateInstance %s -> 0x%08lx", guidName(clsid).c_str(), hr);
    return hr;
}

bool passThroughOnly()
{
    static const bool value = [] {
        wchar_t exe[MAX_PATH] = L"";
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::wstring p = lower(exe);
        return p.find(L"\\blackmagic design\\") != std::wstring::npos;
    }();
    return value;
}

} // namespace thdmi
