// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <QString>

namespace thdmi {

// code: "de", "en" or empty for the system language. Switches live
// (all widgets receive QEvent::LanguageChange).
void applyLanguage(const QString& code);
QString currentLanguageSetting();

} // namespace thdmi
