// Teams-to-HDMIOutput-Tool - virtual device: diagnostic log
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <windows.h>

#include <string>

namespace thdmi {

// Writes to %ProgramData%\Teams-to-HDMIOutput-Tool\logs\device-<exe>-<pid>.log
// (enabled unless HKLM\Software\Teams-to-HDMIOutput-Tool\Logging = 0).
void logf(const char* fmt, ...);
// Like logf, but only the first few calls per key and then every n-th one (per-frame calls).
void logRated(const char* key, const char* fmt, ...); // key: a string literal
// true when the log is written (off when the program or HKLM switch it off)
bool logActive();

std::string guidName(REFIID riid);    // "IID_IDeckLinkOutput {BE2D...}" or the plain GUID
std::string attrName(unsigned long long id);
std::string configName(unsigned long long id);
std::string statusName(unsigned long long id);
std::string apiInfoName(unsigned long long id);
std::string modeName(unsigned long long id);
std::string pixelFormatName(unsigned long long id);
std::string narrow(const wchar_t* s);

} // namespace thdmi
