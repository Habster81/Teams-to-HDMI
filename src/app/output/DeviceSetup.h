// Teams-to-HDMIOutput-Tool - registry: devices offered to Teams, registration state, autostart
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <string>
#include <vector>

namespace thdmi {

enum class Registration {
    Registered,      // our DLL answers for the DeckLink classes
    NotRegistered,   // nothing registered (installation incomplete)
    OtherDriver,     // Desktop Video (re)registered itself after us, e.g. after an update
};

struct RegistrationInfo {
    Registration state = Registration::NotRegistered;
    std::wstring path;         // DLL registered for CDeckLinkIterator
    std::wstring desktopVideo; // Blackmagic driver passed through (empty: none)
};

RegistrationInfo registrationInfo();

// Registers the installed virtual device again (regsvr32, asks for administrator rights).
// Takes the DeckLink classes back after a Desktop Video update and passes its devices through.
bool reactivateDevice();

// Written to HKCU, read by the virtual device when Teams enumerates the devices.
// formats: "all", "50" or "60".
void writeDeviceList(const std::vector<std::wstring>& names, const std::wstring& formats, bool logging);

// Windows autostart (HKCU Run key)
bool autostartEnabled();
bool setAutostart(bool on, const std::wstring& exePath);

std::wstring logFolder(); // %ProgramData%\Teams-to-HDMIOutput-Tool\logs

} // namespace thdmi
