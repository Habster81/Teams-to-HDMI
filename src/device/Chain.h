// Teams-to-HDMIOutput-Tool - pass-through to an installed Blackmagic Desktop Video driver
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <windows.h>

#include <string>

namespace thdmi {

// When Desktop Video was registered for the DeckLink classes before us, DllRegisterServer keeps its
// DLL path here (one value per CLSID) and puts it back on DllUnregisterServer.
// HKLM\Software\Habster\Teams-to-HDMIOutput-Tool\Chain (kept outside the key the uninstaller deletes)  "{CLSID}" = "C:\...\DeckLinkAPI64.dll"
constexpr const wchar_t* kChainKey = L"Software\\Habster\\Teams-to-HDMIOutput-Tool\\Chain";

std::wstring chainedPath(REFCLSID clsid);

// Creates the object of the original driver. Fails (CLASS_E_CLASSNOTAVAILABLE) when no driver is
// chained or it cannot be loaded; the driver DLL then stays loaded for the life of the process.
HRESULT chainCreate(REFCLSID clsid, REFIID riid, void** ppv);

// Processes of Blackmagic itself (Desktop Video Setup, Media Express, ...) only see the real devices.
bool passThroughOnly();

} // namespace thdmi
