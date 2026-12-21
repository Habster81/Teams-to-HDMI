// Teams-to-HDMIOutput-Tool - virtual device: diagnostic log
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "Log.h"

#include "DeckLinkNames.h"
#include "../common/SharedProtocol.h"

#include <shlobj.h>
#include <share.h>

#include <cstdarg>
#include <cstdio>
#include <map>
#include <mutex>

namespace thdmi {

namespace {
std::mutex g_mutex;
FILE* g_file = nullptr;
bool g_init = false;
bool g_enabled = true;
std::map<const char*, unsigned long> g_rates; // keys are string literals: no allocation per call

void openLog()
{
    g_init = true;
    DWORD value = 1, size = sizeof(value);
    // set by the program (HKCU), or machine wide (HKLM)
    if (RegGetValueW(HKEY_CURRENT_USER, shm::kRegKey, L"Logging", RRF_RT_REG_DWORD, nullptr, &value, &size)
            == ERROR_SUCCESS
        || (size = sizeof(value),
            RegGetValueW(HKEY_LOCAL_MACHINE, shm::kRegMachineKey, L"Logging", RRF_RT_REG_DWORD, nullptr, &value, &size)
                == ERROR_SUCCESS))
        g_enabled = value != 0;
    if (!g_enabled)
        return;
    PWSTR programData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &programData)))
        return;
    std::wstring dir = std::wstring(programData) + L"\\" + shm::kLogDir;
    CoTaskMemFree(programData);
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    wchar_t exe[MAX_PATH] = L"";
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* base = wcsrchr(exe, L'\\');
    base = base ? base + 1 : exe;
    std::wstring name(base);
    const size_t dot = name.rfind(L'.');
    if (dot != std::wstring::npos)
        name.resize(dot);
    wchar_t file[64];
    swprintf(file, 64, L"-%lu.log", GetCurrentProcessId());
    const std::wstring path = dir + L"\\device-" + name + file;
    g_file = _wfsopen(path.c_str(), L"a", _SH_DENYNO);
    if (g_file) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(g_file, "==== %04d-%02d-%02d %02d:%02d:%02d virtual device loaded into %s (pid %lu)\n", st.wYear,
                st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, narrow(exe).c_str(), GetCurrentProcessId());
        fflush(g_file);
    }
}

void vlog(const char* fmt, va_list ap)
{
    if (!g_init)
        openLog();
    if (!g_file)
        return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_file, "%02d:%02d:%02d.%03d [%5lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            GetCurrentThreadId());
    vfprintf(g_file, fmt, ap);
    fputc('\n', g_file);
    fflush(g_file);
}

template <size_t N>
std::string lookup(const names::EnumName (&table)[N], unsigned long long id)
{
    for (const auto& e : table)
        if (e.value == id)
            return e.name;
    char buf[48];
    const unsigned v = unsigned(id);
    const char c[5] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v), 0};
    bool printable = true;
    for (int i = 0; i < 4; ++i)
        printable = printable && c[i] >= 32 && c[i] < 127;
    if (printable)
        snprintf(buf, sizeof buf, "0x%08x '%s'", v, c);
    else
        snprintf(buf, sizeof buf, "0x%llx", id);
    return buf;
}
} // namespace

void logf(const char* fmt, ...)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    va_list ap;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}

bool logActive()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_init)
        openLog();
    return g_file != nullptr;
}

void logRated(const char* key, const char* fmt, ...)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_init)
        openLog();
    if (!g_file)
        return; // logging off: nothing to count
    const unsigned long n = ++g_rates[key];
    if (n > 5 && n % 500 != 0)
        return;
    va_list ap;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}

std::string guidName(REFIID riid)
{
    char buf[128];
    snprintf(buf, sizeof buf, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", riid.Data1, riid.Data2,
             riid.Data3, riid.Data4[0], riid.Data4[1], riid.Data4[2], riid.Data4[3], riid.Data4[4], riid.Data4[5],
             riid.Data4[6], riid.Data4[7]);
    for (const auto& g : names::kGuids)
        if (IsEqualGUID(g.guid, riid))
            return std::string(g.name) + " " + buf;
    static const struct { GUID g; const char* n; } extra[] = {
        {{0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}, "IID_IUnknown"},
        {{0x00000003, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}, "IID_IMarshal"},
        {{0x00000001, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}, "IID_IClassFactory"},
        {{0x94EA2B94, 0xE9CC, 0x49E0, {0xC0, 0xFF, 0xEE, 0x64, 0xCA, 0x8F, 0x5B, 0x90}}, "IID_IAgileObject"},
        {{0x00000018, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}, "IID_IStdMarshalInfo"},
        {{0x0000001B, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}, "IID_IIdentityUnmarshal"},
        {{0x00000019, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}, "IID_IExternalConnection"},
        {{0x4C1E39E1, 0xE3E3, 0x4296, {0xAA, 0x86, 0xEC, 0x93, 0x8D, 0x89, 0x6E, 0x92}}, "IID_INoMarshal"},
    };
    for (const auto& e : extra)
        if (IsEqualGUID(e.g, riid))
            return std::string(e.n) + " " + buf;
    return buf;
}

std::string attrName(unsigned long long id) { return lookup(names::kAttributes, id); }
std::string configName(unsigned long long id) { return lookup(names::kConfiguration, id); }
std::string statusName(unsigned long long id) { return lookup(names::kStatus, id); }
std::string apiInfoName(unsigned long long id) { return lookup(names::kApiInformation, id); }
std::string modeName(unsigned long long id) { return lookup(names::kDisplayModes, id); }
std::string pixelFormatName(unsigned long long id) { return lookup(names::kPixelFormats, id); }

std::string narrow(const wchar_t* s)
{
    if (!s)
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? n - 1 : 0, '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);
    return out;
}

} // namespace thdmi
