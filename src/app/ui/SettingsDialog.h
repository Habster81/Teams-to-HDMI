// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <QDialog>

class QComboBox;
class QCheckBox;
class QLineEdit;
class QSpinBox;

namespace thdmi {

struct AppSettings {
    bool checkUpdatesOnStart = true;
    bool runOnStartup = false;
    bool keepInTray = false;
    bool deviceLog = true;
    int processing = 0; // Processing: 0 automatic, 1 prefer GPU, 2 prefer CPU
    // remote control (REST API)
    bool apiEnabled = true;
    int apiPort = 8765;
    bool apiNetwork = false; // false: only this computer (127.0.0.1)
    QString apiToken;
};

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(const AppSettings& app, const QString& language, QWidget* parent = nullptr);
    AppSettings appSettings() const;
    QString language() const;

signals:
    void checkForUpdatesRequested();
    void supportRequested();

private:
    QComboBox* m_lang;
    QCheckBox* m_runOnStartup;
    QCheckBox* m_keepInTray;
    QCheckBox* m_deviceLog;
    QCheckBox* m_checkOnStart;
    QComboBox* m_processing;
    QCheckBox* m_apiEnabled;
    QSpinBox* m_apiPort;
    QCheckBox* m_apiNetwork;
    QLineEdit* m_apiToken;
};

} // namespace thdmi
