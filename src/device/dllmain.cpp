// Teams-to-HDMIOutput-Tool - virtual device: COM entry points and registration
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "Chain.h"
#include "Device.h"

#include "Log.h"
#include "../common/SharedProtocol.h"

#include <olectl.h>

#include <string>

using namespace thdmi;

namespace {

class ClassFactory final : public IClassFactory {
public:
    explicit ClassFactory(const CLSID& clsid) : m_clsid(clsid) { ++g_objects; }
    ~ClassFactory() { --g_objects; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --m_ref;
        if (!r)
            delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (ppv)
            *ppv = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        return createObject(m_clsid, riid, ppv);
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override
    {
        if (lock)
            ++g_locks;
        else
            --g_locks;
        return S_OK;
    }

private:
    CLSID m_clsid;
    std::atomic<ULONG> m_ref{1};
};

std::wstring guidString(const GUID& g)
{
    wchar_t buf[64];
    StringFromGUID2(g, buf, 64);
    return buf;
}

std::wstring modulePath()
{
    wchar_t path[MAX_PATH] = L"";
    GetModuleFileNameW(g_module, path, MAX_PATH);
    return path;
}

LSTATUS setString(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value)
{
    return RegSetKeyValueW(root, key.c_str(), name, REG_SZ, value.c_str(), DWORD((value.size() + 1) * sizeof(wchar_t)));
}

std::wstring registeredPath(const std::wstring& key)
{
    wchar_t existing[MAX_PATH] = L"";
    DWORD size = sizeof(existing);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, (key + L"\\InprocServer32").c_str(), nullptr, RRF_RT_REG_SZ, nullptr,
                     existing, &size)
        != ERROR_SUCCESS)
        return {};
    return existing;
}

bool fileExists(const std::wstring& path)
{
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Registered under HKLM\Software\Classes (64 bit view). When Blackmagic Desktop Video (or another
// DeckLink driver) owns a class, its DLL path is kept in kChainKey: our objects pass its real devices
// through to Teams and add the virtual outputs. DllUnregisterServer puts the original back.
HRESULT registerServer()
{
    const std::wstring path = modulePath();
    for (const ClassEntry& c : registeredClasses()) {
        const std::wstring id = guidString(*c.clsid);
        const std::wstring key = L"Software\\Classes\\CLSID\\" + id;
        const std::wstring existing = registeredPath(key);
        if (!existing.empty() && _wcsicmp(existing.c_str(), path.c_str()) != 0) {
            if (fileExists(existing)) {
                // Desktop Video was (re)installed after us: remember its DLL, then take over the class.
                logf("DllRegisterServer: %s owned by %s - passed through", narrow(c.name).c_str(),
                     narrow(existing.c_str()).c_str());
                if (setString(HKEY_LOCAL_MACHINE, kChainKey, id.c_str(), existing) != ERROR_SUCCESS)
                    return SELFREG_E_CLASS;
            } else {
                RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, kChainKey, id.c_str());
            }
        } else if (existing.empty()) {
            RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, kChainKey, id.c_str());
        } else if (!fileExists(chainedPath(*c.clsid))) {
            // ours already; Desktop Video has been uninstalled in the meantime
            RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, kChainKey, id.c_str());
        }
        if (setString(HKEY_LOCAL_MACHINE, key, nullptr, std::wstring(L"Teams-to-HDMIOutput-Tool ") + c.name)
                != ERROR_SUCCESS
            || setString(HKEY_LOCAL_MACHINE, key + L"\\InprocServer32", nullptr, path) != ERROR_SUCCESS
            || setString(HKEY_LOCAL_MACHINE, key + L"\\InprocServer32", L"ThreadingModel", L"Both") != ERROR_SUCCESS)
            return SELFREG_E_CLASS;
    }
    return S_OK;
}

HRESULT unregisterServer()
{
    const std::wstring path = modulePath();
    for (const ClassEntry& c : registeredClasses()) {
        const std::wstring id = guidString(*c.clsid);
        const std::wstring key = L"Software\\Classes\\CLSID\\" + id;
        const std::wstring existing = registeredPath(key);
        if (!existing.empty() && _wcsicmp(existing.c_str(), path.c_str()) != 0)
            continue; // belongs to someone else (Desktop Video re-registered itself)
        const std::wstring original = chainedPath(*c.clsid);
        if (fileExists(original)) {
            // give the class back to Desktop Video
            setString(HKEY_LOCAL_MACHINE, key, nullptr, std::wstring(c.name));
            setString(HKEY_LOCAL_MACHINE, key + L"\\InprocServer32", nullptr, original);
            setString(HKEY_LOCAL_MACHINE, key + L"\\InprocServer32", L"ThreadingModel", L"Both");
        } else {
            RegDeleteTreeW(HKEY_LOCAL_MACHINE, key.c_str());
        }
        RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, kChainKey, id.c_str());
    }
    // only succeed when empty
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, kChainKey);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, L"Software\\Habster\\Teams-to-HDMIOutput-Tool");
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, L"Software\\Habster");
    return S_OK;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

extern "C" HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = nullptr;
    bool known = false;
    for (const ClassEntry& c : registeredClasses())
        known = known || IsEqualCLSID(*c.clsid, clsid);
    if (!known) {
        logf("DllGetClassObject: class not available %s", guidName(clsid).c_str());
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    logf("DllGetClassObject %s", guidName(clsid).c_str());
    auto* f = new ClassFactory(clsid);
    const HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

extern "C" HRESULT STDAPICALLTYPE DllCanUnloadNow()
{
    return g_objects.load() == 0 && g_locks.load() == 0 ? S_OK : S_FALSE;
}

extern "C" HRESULT STDAPICALLTYPE DllRegisterServer() { return registerServer(); }

extern "C" HRESULT STDAPICALLTYPE DllUnregisterServer() { return unregisterServer(); }
