// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include "SettingsDialog.h"
#include "Updater.h"
#include "../api/ApiServer.h"
#include "../output/OutputEngine.h"
#include "../output/ResourceMonitor.h"

#include <QMainWindow>

#include <array>
#include <memory>
#include <vector>

class QComboBox;
class QLabel;
class QPushButton;
class QLineEdit;
class QSpinBox;
class QSystemTrayIcon;
class QVBoxLayout;
class QMenu;
class QCheckBox;
class QAction;
class QTimer;

namespace thdmi {

constexpr int kOutputs = 8;    // HDMI outputs
constexpr int kMaxInputs = 10; // Teams inputs over all HDMI outputs (= shm::kMaxDevices)

class MainWindow : public QMainWindow, public ApiController {
    Q_OBJECT
public:
    explicit MainWindow(bool screenshotMode = false);
    ~MainWindow() override;

    void startupTasks(bool checkUpdates, bool minimized);
    void showFromTray();
    bool keepInTray() const { return m_app.keepInTray; }
    void setAllRunning(bool on);
    void escapePressed(); // from the low-level keyboard hook

    // remote control (REST API), outputs/inputs/presets from 1
    QJsonObject apiState() override;
    bool apiSetProgram(int output, int input) override;
    bool apiSetRunning(int output, bool running) override;
    void apiSetAllRunning(bool running) override;
    bool apiSetTransition(int output, bool mix, int durationMs) override;
    QJsonArray apiPresets() override;
    QJsonObject apiSavePreset(const QString& name) override;
    bool apiRecallPreset(int id) override;
    bool apiDeletePreset(int id) override;
    QJsonObject apiSnapshot(int output) override;
    bool apiSetAudioSource(int output, int input) override;
    QJsonObject apiNdiSources() override;
    QJsonObject apiActiveSpeaker(int output) override;
    int apiSetActiveSpeaker(int output, const QJsonValue& enabled, const QJsonValue& source, int delayMs) override;

protected:
    void closeEvent(QCloseEvent* e) override;
    void changeEvent(QEvent* e) override;
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    struct Panel {
        QLineEdit* name = nullptr;
        QComboBox* monitor = nullptr;
        QComboBox* audio = nullptr;
        QComboBox* scaling = nullptr;
        QComboBox* idle = nullptr;
        QSpinBox* delay = nullptr;
        QCheckBox* enabled = nullptr;
        QPushButton* startStop = nullptr;
        QLabel* status = nullptr;
        QLabel* details = nullptr;
        // mixer: Teams inputs of this output
        QSpinBox* inputs = nullptr;
        QPushButton* names = nullptr;
        // optional input "Active Speaker (NDI)": Teams offers the active speaker only over NDI
        QWidget* asRow = nullptr;
        QCheckBox* asEnabled = nullptr;
        QComboBox* asSource = nullptr; // empty = automatic (Active Speaker of this PC)
        QSpinBox* asDelay = nullptr;
        QPushButton* asSearch = nullptr;
        QWidget* mixerRow = nullptr;
        QWidget* transitionRow = nullptr;
        std::vector<QPushButton*> sources;
        QComboBox* transition = nullptr;
        QSpinBox* mixMs = nullptr;
        QComboBox* audioFrom = nullptr; // sound source: automatic or one Teams input
    };
    struct Mixer {
        int inputs = 1;    // Teams inputs (virtual devices) of this output
        QStringList names; // custom Teams names, empty = default
        int program = 0;   // input shown, from 0
        bool mix = false;  // transition: crossfade instead of cut
        int mixMs = 500;
        int audioInput = -1; // sound from this input (from 0, Teams then NDI inputs), -1 = automatic
        struct Ndi {
            QString source; // NDI name, e.g. "PC (MS Teams - Active Speaker)"
            int delayMs = 0;
        };
        std::vector<Ndi> ndi; // 0 or 1: the input "Active Speaker (NDI)" after the Teams inputs
        int total() const { return inputs + int(ndi.size()); }
    };
    struct Preset {
        int id = 0;
        QString name;
        std::vector<int> program; // per output: input from 1 (0 = unchanged)
    };

    void buildUi();
    void buildMenus();
    void updateTray();
    void loadSettings();
    void saveSettings();
    void applyOutputs(); // UI -> engines + registry for the virtual device
    void refreshDevices();
    void updateStatus();
    void updateRegistrationBanner();
    void openSettings();
    void quitApp();
    OutputConfig configFromPanel(int i) const;
    bool engineWanted(int i) const;
    void setRunning(int i, bool on);
    void updateRunButtons();
    void updateKeyboardHook();
    // mixer
    int inputsUsed() const;
    void enforceInputBudget();
    void updateInputLimits();
    int firstDevice(int output) const;
    QString inputName(int output, int input) const; // short, for the buttons
    std::wstring teamsName(int output, int input) const;
    std::vector<std::wstring> deviceList() const;
    void rebuildSources(int output);
    void updateSourceButtons(int output, const OutputStatus* st);
    void selectProgram(int output, int input);
    void editInputNames(int output);
    void fillActiveSpeakerSources(int output);
    void activeSpeakerFromPanel(int output);
    bool isNdi(int output, int input) const { return input >= m_mixers[size_t(output)].inputs; }
    QString waitingText(int output, int input) const;
    // presets and API
    void loadPresets();
    void savePresets();
    void rebuildPresetCombo();
    void startApi();
    // resource display: measured only while the window is visible
    bool windowShown() const;
    void updateTimers();
    void updateResources();

    Updater* m_updater;
    AppSettings m_app;
    bool m_persist = true;
    bool m_quitting = false;
    bool m_building = false;
    int m_count = 1;
    QString m_formats = QStringLiteral("all");
    std::array<OutputConfig, kOutputs> m_configs;
    std::array<std::unique_ptr<OutputEngine>, kOutputs> m_engines;
    std::array<Panel, kOutputs> m_panels;
    std::array<bool, kOutputs> m_running{}; // not saved: every output starts paused
    std::array<Mixer, kOutputs> m_mixers;
    QList<Preset> m_presets;
    int m_nextPresetId = 1;
    ApiServer* m_api = nullptr;
    QLabel* m_inputsUsed = nullptr;
    QComboBox* m_presetCombo = nullptr;
    QPushButton* m_startAll = nullptr;
    QPushButton* m_pauseAll = nullptr;
    QAction* m_trayStartAll = nullptr;
    QAction* m_trayPauseAll = nullptr;
    QSpinBox* m_countSpin = nullptr;
    QComboBox* m_formatCombo = nullptr;
    QLabel* m_banner = nullptr;
    QPushButton* m_reactivate = nullptr;
    QLabel* m_restartHint = nullptr;
    QSystemTrayIcon* m_tray = nullptr;
    QMenu* m_trayMenu = nullptr;
    QString m_namesAtTeamsStart;
    QLabel* m_resources = nullptr;
    QTimer* m_statusTimer = nullptr;
    QTimer* m_resourceTimer = nullptr;
    std::unique_ptr<ResourceMonitor> m_monitor;
    QString m_trayResources; // second part of the tray tooltip
};

} // namespace thdmi
