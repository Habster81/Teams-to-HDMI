// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "MainWindow.h"

#include "Language.h"
#include "UpdateDialog.h"
#include "../output/DeviceSetup.h"
#include "../output/Convert.h"
#include "../output/Displays.h"
#include "../output/Ndi.h"
#include "../output/PictureArea.h"
#include "../../common/SharedProtocol.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QHideEvent>
#include <QSettings>
#include <QSpinBox>
#include <QStatusBar>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <windows.h>

namespace thdmi {

static_assert(kMaxInputs == shm::kMaxDevices, "UI and virtual device must offer the same number of Teams inputs");
static_assert(kOutputs <= kMaxInputs, "every HDMI output needs at least one Teams input");

namespace {
// Esc while an output runs: low-level keyboard hook on the GUI thread (Qt pumps its messages).
// The key is passed on (CallNextHookEx), so Teams still receives it.
HHOOK g_escHook = nullptr;
MainWindow* g_escTarget = nullptr;

LRESULT CALLBACK escHookProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        if (k->vkCode == VK_ESCAPE && !(k->flags & LLKHF_INJECTED) && g_escTarget)
            QMetaObject::invokeMethod(g_escTarget, &MainWindow::escapePressed, Qt::QueuedConnection);
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// a background process may not simply take the focus; attaching to the foreground thread allows it
void forceForeground(HWND me)
{
    HWND fg = GetForegroundWindow();
    const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD myThread = GetCurrentThreadId();
    if (fgThread && fgThread != myThread) {
        AttachThreadInput(myThread, fgThread, TRUE);
        SetForegroundWindow(me);
        BringWindowToTop(me);
        AttachThreadInput(myThread, fgThread, FALSE);
    } else {
        SetForegroundWindow(me);
    }
}

QString pixelFormatText(uint32_t f)
{
    switch (f) {
    case shm::PixUYVY8: return QStringLiteral("YUV 4:2:2 8 bit");
    case shm::PixV210: return QStringLiteral("YUV 4:2:2 10 bit");
    case shm::PixBGRA8: return QStringLiteral("BGRA 8 bit");
    case shm::PixARGB8: return QStringLiteral("ARGB 8 bit");
    default: return QString();
    }
}
QString joinNames(const std::vector<std::wstring>& names)
{
    QStringList l;
    for (const auto& n : names)
        l << QString::fromStdWString(n);
    return l.join(QLatin1Char('|'));
}
} // namespace

MainWindow::MainWindow(bool screenshotMode) : m_updater(new Updater(this)), m_persist(!screenshotMode)
{
    setWindowTitle(QStringLiteral("Teams-to-HDMIOutput-Tool"));
    for (int i = 0; i < kOutputs; ++i) {
        m_configs[size_t(i)].index = i + 1;
        m_configs[size_t(i)].name = (QStringLiteral("HDMI Out %1").arg(i + 1)).toStdWString();
        m_engines[size_t(i)] = std::make_unique<OutputEngine>(i + 1);
    }
    loadSettings();
    loadPresets();
    for (int i = 0; i < kOutputs; ++i)
        m_engines[size_t(i)]->setProgram(m_mixers[size_t(i)].program);
    m_namesAtTeamsStart = joinNames(deviceList());

    connect(m_updater, &Updater::updateAvailable, this, [this](const UpdateInfo& info) {
        const QString lang = currentLanguageSetting().isEmpty()
                                 ? QLocale::system().name().section(QLatin1Char('_'), 0, 0)
                                 : currentLanguageSetting();
        if (!isVisible())
            showFromTray();
        UpdateDialog dlg(m_updater, info, lang, this);
        dlg.exec();
    });
    connect(m_updater, &Updater::upToDate, this, [this](const QVersionNumber& latest) {
        QMessageBox::information(this, tr("Updates"),
                                 tr("You are using the latest version (%1).").arg(latest.toString()));
    });
    connect(m_updater, &Updater::checkFailed, this, [this](const QString& err) {
        QMessageBox::warning(this, tr("Updates"), tr("The update check failed:\n%1").arg(err));
    });

    buildMenus();
    buildUi();
    applyOutputs();
    updateTray();

    // status: twice a second while the window is visible, every 2 s while it is hidden (tray, Esc hook)
    m_statusTimer = new QTimer(this);
    connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::updateStatus);
    m_statusTimer->start(500);
    // resources: every second while visible; hidden: only process times for the tray tooltip, every 5 s
    m_monitor = std::make_unique<ResourceMonitor>();
    m_resourceTimer = new QTimer(this);
    connect(m_resourceTimer, &QTimer::timeout, this, &MainWindow::updateResources);
    updateTimers();

    m_api = new ApiServer(this, this);
    startApi();
}

MainWindow::~MainWindow()
{
    if (m_api)
        m_api->stop();
    if (g_escHook) {
        UnhookWindowsHookEx(g_escHook);
        g_escHook = nullptr;
    }
    g_escTarget = nullptr;
    for (auto& e : m_engines)
        e.reset();
}

// ------------------------------------------------------------------ settings
void MainWindow::loadSettings()
{
    QSettings s;
    m_app.checkUpdatesOnStart = s.value(QStringLiteral("updates/checkOnStart"), true).toBool();
    m_app.keepInTray = s.value(QStringLiteral("general/keepInTray"), false).toBool();
    m_app.deviceLog = s.value(QStringLiteral("general/deviceLog"), true).toBool();
    m_app.processing = std::clamp(s.value(QStringLiteral("general/processing"), 0).toInt(), 0, 2);
    m_app.runOnStartup = autostartEnabled();
    m_count = std::clamp(s.value(QStringLiteral("outputs/count"), 1).toInt(), 1, kOutputs);
    m_formats = s.value(QStringLiteral("outputs/formats"), QStringLiteral("all")).toString();
    const auto monitors = enumerateMonitors();
    for (int i = 0; i < kOutputs; ++i) {
        OutputConfig& c = m_configs[size_t(i)];
        const QString g = QStringLiteral("outputs/%1/").arg(i + 1);
        c.name = s.value(g + QStringLiteral("name"), QStringLiteral("HDMI Out %1").arg(i + 1)).toString().toStdWString();
        // default: first output on the first monitor that is not the main screen
        QString defMonitor;
        int secondary = 0;
        for (const auto& m : monitors)
            if (!m.primary && secondary++ == i)
                defMonitor = QString::fromStdWString(m.device);
        c.monitor = s.value(g + QStringLiteral("monitor"), defMonitor).toString().toStdWString();
        c.audioDevice = s.value(g + QStringLiteral("audio")).toString().toStdWString();
        c.scaling = Scaling(std::clamp(s.value(g + QStringLiteral("scaling"), 0).toInt(), 0, 3));
        c.idle = IdlePicture(std::clamp(s.value(g + QStringLiteral("idle"), 0).toInt(), 0, 2));
        c.audioDelayMs = std::clamp(s.value(g + QStringLiteral("audioDelay"), 60).toInt(), 20, 500);
        c.enabled = s.value(g + QStringLiteral("enabled"), true).toBool();
        Mixer& mx = m_mixers[size_t(i)];
        mx.inputs = std::clamp(s.value(g + QStringLiteral("inputs"), 1).toInt(), 1, kMaxInputs);
        mx.names = s.value(g + QStringLiteral("inputNames")).toStringList();
        mx.program = std::max(0, s.value(g + QStringLiteral("program"), 0).toInt());
        mx.mix = s.value(g + QStringLiteral("transition")).toString() == QLatin1String("mix");
        mx.mixMs = std::clamp(s.value(g + QStringLiteral("mixMs"), 500).toInt(), 100, 5000);
        mx.audioInput = std::clamp(s.value(g + QStringLiteral("audioFrom"), -1).toInt(), -1, kMaxInputs + kMaxNdiInputs - 1);
        mx.ndi.clear();
        if (s.contains(g + QStringLiteral("activeSpeaker"))) {
            if (s.value(g + QStringLiteral("activeSpeaker")).toBool())
                mx.ndi.push_back({s.value(g + QStringLiteral("activeSpeakerSource")).toString(),
                                  std::clamp(s.value(g + QStringLiteral("activeSpeakerDelay"), 0).toInt(), 0, 500)});
        } else { // 0.4.0: list of NDI sources, the first one becomes the Active Speaker input
            const QStringList ndiSources = s.value(g + QStringLiteral("ndiSources")).toStringList();
            const QVariantList ndiDelays = s.value(g + QStringLiteral("ndiDelays")).toList();
            if (!ndiSources.isEmpty())
                mx.ndi.push_back({ndiSources[0], std::clamp(ndiDelays.value(0).toInt(), 0, 500)});
        }
    }
    m_app.apiEnabled = s.value(QStringLiteral("api/enabled"), true).toBool();
    m_app.apiPort = std::clamp(s.value(QStringLiteral("api/port"), 8765).toInt(), 1024, 65535);
    m_app.apiNetwork = s.value(QStringLiteral("api/network"), false).toBool();
    m_app.apiToken = s.value(QStringLiteral("api/token")).toString();
    enforceInputBudget();
}

void MainWindow::saveSettings()
{
    if (!m_persist)
        return;
    QSettings s;
    s.setValue(QStringLiteral("updates/checkOnStart"), m_app.checkUpdatesOnStart);
    s.setValue(QStringLiteral("general/keepInTray"), m_app.keepInTray);
    s.setValue(QStringLiteral("general/deviceLog"), m_app.deviceLog);
    s.setValue(QStringLiteral("general/processing"), m_app.processing);
    s.setValue(QStringLiteral("outputs/count"), m_count);
    s.setValue(QStringLiteral("outputs/formats"), m_formats);
    for (int i = 0; i < kOutputs; ++i) {
        const OutputConfig& c = m_configs[size_t(i)];
        const QString g = QStringLiteral("outputs/%1/").arg(i + 1);
        s.setValue(g + QStringLiteral("name"), QString::fromStdWString(c.name));
        s.setValue(g + QStringLiteral("monitor"), QString::fromStdWString(c.monitor));
        s.setValue(g + QStringLiteral("audio"), QString::fromStdWString(c.audioDevice));
        s.setValue(g + QStringLiteral("scaling"), int(c.scaling));
        s.setValue(g + QStringLiteral("idle"), int(c.idle));
        s.setValue(g + QStringLiteral("audioDelay"), c.audioDelayMs);
        s.setValue(g + QStringLiteral("enabled"), c.enabled);
        const Mixer& mx = m_mixers[size_t(i)];
        s.setValue(g + QStringLiteral("inputs"), mx.inputs);
        s.setValue(g + QStringLiteral("inputNames"), mx.names);
        s.setValue(g + QStringLiteral("program"), mx.program);
        s.setValue(g + QStringLiteral("transition"), mx.mix ? QStringLiteral("mix") : QStringLiteral("cut"));
        s.setValue(g + QStringLiteral("mixMs"), mx.mixMs);
        s.setValue(g + QStringLiteral("audioFrom"), mx.audioInput);
        s.setValue(g + QStringLiteral("activeSpeaker"), !mx.ndi.empty());
        s.setValue(g + QStringLiteral("activeSpeakerSource"), mx.ndi.empty() ? QString() : mx.ndi[0].source);
        s.setValue(g + QStringLiteral("activeSpeakerDelay"), mx.ndi.empty() ? 0 : mx.ndi[0].delayMs);
        s.remove(g + QStringLiteral("ndiSources"));
        s.remove(g + QStringLiteral("ndiDelays"));
    }
    s.setValue(QStringLiteral("api/enabled"), m_app.apiEnabled);
    s.setValue(QStringLiteral("api/port"), m_app.apiPort);
    s.setValue(QStringLiteral("api/network"), m_app.apiNetwork);
    s.setValue(QStringLiteral("api/token"), m_app.apiToken);
}

// ------------------------------------------------------------------ UI
void MainWindow::buildMenus()
{
    menuBar()->clear();
    QMenu* file = menuBar()->addMenu(tr("&File"));
    QAction* settings = file->addAction(tr("&Settings..."), this, &MainWindow::openSettings);
    settings->setShortcut(QKeySequence::Preferences);
    file->addAction(tr("Open &log folder"), this, [] {
        const QString dir = QString::fromStdWString(logFolder());
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    file->addAction(tr("Save current &pictures (diagnostics)"), this, [this] {
        int saved = 0;
        for (int i = 1; i <= m_count; ++i)
            saved += apiSnapshot(i).isEmpty() ? 0 : 1;
        statusBar()->showMessage(saved ? tr("%n picture(s) saved in the log folder (File › Open log folder).", nullptr, saved)
                                       : tr("No picture from Teams to save."),
                                 10000);
    });
    file->addSeparator();
    file->addAction(tr("&Quit"), this, &MainWindow::quitApp);
    QMenu* help = menuBar()->addMenu(tr("&Help"));
    help->addAction(tr("&Manual"), this, [] { QDesktopServices::openUrl(QUrl(web::kArchive.toString() + QStringLiteral("#manual"))); });
    help->addAction(tr("Check for &updates"), this, [this] { m_updater->check(false); });
    help->addAction(tr("&Version archive"), this, [] { QDesktopServices::openUrl(web::kArchive); });
    help->addSeparator();
    help->addAction(tr("&About"), this, [this] {
        QMessageBox::about(
            this, tr("About"),
            tr("<h3>Teams-to-HDMIOutput-Tool %1</h3>"
               "<p>Offers the HDMI outputs of this computer to Microsoft Teams as video hardware outputs "
               "(\"Send video to hardware\"), without NDI and converters.</p>"
               "<p>© 2026 Reto Haberthür · Freeware</p>"
               "<p>Microsoft Teams is a trademark of Microsoft. Blackmagic Design and DeckLink are trademarks of "
               "Blackmagic Design Pty. Ltd. NDI® is a registered trademark of Vizrt NDI AB. This tool is not affiliated with "
                          "Microsoft, Blackmagic Design or Vizrt.</p>")
                .arg(Updater::currentVersion().toString()));
    });
}

void MainWindow::buildUi()
{
    m_building = true;
    auto* central = new QWidget;
    auto* lay = new QVBoxLayout(central);

    m_banner = new QLabel;
    m_banner->setWordWrap(true);
    m_banner->setTextFormat(Qt::RichText);
    m_banner->setObjectName(QStringLiteral("banner"));
    m_reactivate = new QPushButton(tr("Re-activate virtual device"));
    m_reactivate->setToolTip(tr("Registers the virtual device again (administrator rights). Installed Blackmagic "
                                "devices stay available in Teams."));
    connect(m_reactivate, &QPushButton::clicked, this, [this] {
        if (!reactivateDevice())
            QMessageBox::warning(this, QStringLiteral("Teams-to-HDMIOutput-Tool"),
                                 tr("The virtual device could not be registered. Please run the installer again."));
        updateRegistrationBanner();
    });
    auto* bannerRow = new QHBoxLayout;
    bannerRow->addWidget(m_banner, 1);
    bannerRow->addWidget(m_reactivate, 0, Qt::AlignTop);
    lay->addLayout(bannerRow);

    auto* howto = new QLabel(
        tr("In Teams: <i>Settings › App permissions › Production capabilities</i> on. In a meeting, open "
           "<i>More options</i> next to a participant, choose <i>Send video to hardware</i> and pick one of the "
           "outputs below."));
    howto->setWordWrap(true);
    howto->setObjectName(QStringLiteral("hint"));
    lay->addWidget(howto);
    auto* escHint = new QLabel(tr("Outputs only appear after <i>Start output</i>. Esc pauses all outputs and "
                                  "brings this window to the front."));
    escHint->setWordWrap(true);
    escHint->setObjectName(QStringLiteral("hint"));
    lay->addWidget(escHint);

    auto* top = new QHBoxLayout;
    m_countSpin = new QSpinBox;
    m_countSpin->setRange(1, kOutputs);
    m_countSpin->setValue(m_count);
    m_formatCombo = new QComboBox;
    m_formatCombo->addItem(tr("All formats"), QStringLiteral("all"));
    m_formatCombo->addItem(tr("50 Hz (1080p50, 1080p25, 1080i50, 720p50)"), QStringLiteral("50"));
    m_formatCombo->addItem(tr("59.94/60 Hz (1080p60, 1080p30, 1080i60, 720p60)"), QStringLiteral("60"));
    m_formatCombo->setCurrentIndex(std::max(0, m_formatCombo->findData(m_formats)));
    m_formatCombo->setToolTip(tr("Video formats the virtual devices offer to Teams. Choose the family that matches "
                                 "the refresh rate of your monitors for smooth motion."));
    top->addWidget(new QLabel(tr("HDMI outputs")));
    top->addWidget(m_countSpin);
    m_inputsUsed = new QLabel;
    m_inputsUsed->setObjectName(QStringLiteral("hint"));
    m_inputsUsed->setToolTip(tr("Teams can address at most %1 inputs over all HDMI outputs.").arg(kMaxInputs));
    top->addWidget(m_inputsUsed);
    top->addSpacing(20);
    top->addWidget(new QLabel(tr("Formats offered to Teams")));
    top->addWidget(m_formatCombo, 1);
    top->addSpacing(20);
    m_startAll = new QPushButton(tr("Start all"));
    m_pauseAll = new QPushButton(tr("Pause all"));
    m_pauseAll->setToolTip(tr("Hides all outputs. Teams keeps the devices and can go on sending. Shortcut: Esc"));
    connect(m_startAll, &QPushButton::clicked, this, [this] { setAllRunning(true); });
    connect(m_pauseAll, &QPushButton::clicked, this, [this] { setAllRunning(false); });
    top->addWidget(m_startAll);
    top->addWidget(m_pauseAll);
    lay->addLayout(top);

    m_restartHint = new QLabel(tr("Restart Teams so that it sees the changed outputs."));
    m_restartHint->setObjectName(QStringLiteral("warn"));
    m_restartHint->setVisible(false);
    lay->addWidget(m_restartHint);

    const auto monitors = enumerateMonitors();
    const auto audio = enumerateAudioOutputs();
    auto* grid = new QWidget;
    auto* gridLay = new QGridLayout(grid);
    gridLay->setContentsMargins(0, 0, 0, 0);
    for (int i = 0; i < kOutputs; ++i) {
        Panel& p = m_panels[size_t(i)];
        const OutputConfig& c = m_configs[size_t(i)];
        auto* box = new QGroupBox(tr("Output %1").arg(i + 1));
        auto* form = new QFormLayout(box);
        p.name = new QLineEdit(QString::fromStdWString(c.name));
        p.name->setMaxLength(40);
        p.name->setToolTip(tr("Name of the output. With one Teams input it is the device name in Teams; with "
                              "several, Teams shows \"<name> · Input 1\", \"<name> · Input 2\" and so on."));
        p.enabled = new QCheckBox(tr("Active"));
        p.enabled->setChecked(c.enabled);
        auto* nameRow = new QHBoxLayout;
        nameRow->addWidget(p.name, 1);
        nameRow->addWidget(p.enabled);
        form->addRow(tr("Name"), nameRow);

        // mixer: how many hardware outputs this HDMI output offers to Teams, and which one is shown
        const Mixer& mx = m_mixers[size_t(i)];
        p.inputs = new QSpinBox;
        p.inputs->setRange(1, kMaxInputs);
        p.inputs->setValue(mx.inputs);
        p.inputs->setToolTip(tr("Number of video hardware outputs this HDMI output offers to Teams. Send one "
                                "participant to each and switch between them below, like with a video mixer."));
        p.names = new QPushButton(tr("Names..."));
        p.names->setToolTip(tr("Names of the Teams inputs"));
        auto* inputsRow = new QHBoxLayout;
        inputsRow->addWidget(p.inputs);
        inputsRow->addWidget(p.names);
        inputsRow->addStretch(1);
        form->addRow(tr("Teams inputs"), inputsRow);
        // Teams offers the active speaker only over NDI: optional extra input
        p.asRow = new QWidget;
        auto* asLay = new QHBoxLayout(p.asRow);
        asLay->setContentsMargins(0, 0, 0, 0);
        p.asEnabled = new QCheckBox(tr("Add as input"));
        p.asEnabled->setChecked(!mx.ndi.empty());
        p.asEnabled->setToolTip(tr("Adds the Teams Active Speaker (whoever is talking) as a further input. Teams offers it "
                                   "only over NDI, not as hardware output: needs NDI turned on in Teams and the free NDI "
                                   "Runtime or NDI Tools. Received only while shown, faded or used for the sound."));
        p.asSource = new QComboBox;
        p.asSource->setToolTip(tr("Automatic takes the Teams Active Speaker of this computer. Other sources found in the "
                                  "network are listed below."));
        p.asDelay = new QSpinBox;
        p.asDelay->setRange(0, 500);
        p.asDelay->setSingleStep(10);
        p.asDelay->setSuffix(QStringLiteral(" ms"));
        p.asDelay->setValue(mx.ndi.empty() ? 0 : mx.ndi[0].delayMs);
        p.asDelay->setToolTip(tr("Delays the Active Speaker picture, to line it up with the Teams inputs."));
        p.asSearch = new QPushButton(tr("Search"));
        p.asSearch->setToolTip(tr("Searches the network for NDI sources again."));
        p.asSource->setEnabled(!mx.ndi.empty());
        p.asDelay->setEnabled(!mx.ndi.empty());
        p.asSearch->setEnabled(!mx.ndi.empty());
        asLay->addWidget(p.asEnabled);
        asLay->addWidget(p.asSource, 1);
        asLay->addWidget(p.asDelay);
        asLay->addWidget(p.asSearch);
        form->addRow(tr("Active Speaker (NDI)"), p.asRow);
        p.mixerRow = new QWidget;
        auto* srcLay = new QHBoxLayout(p.mixerRow);
        srcLay->setContentsMargins(0, 0, 0, 0);
        srcLay->setSpacing(4);
        form->addRow(tr("Program"), p.mixerRow);
        p.transition = new QComboBox;
        p.transition->addItem(tr("Cut"));
        p.transition->addItem(tr("Mix (crossfade)"));
        p.transition->setCurrentIndex(mx.mix ? 1 : 0);
        p.mixMs = new QSpinBox;
        p.mixMs->setRange(100, 5000);
        p.mixMs->setSingleStep(100);
        p.mixMs->setSuffix(QStringLiteral(" ms"));
        p.mixMs->setValue(mx.mixMs);
        p.mixMs->setEnabled(mx.mix);
        p.transition->setToolTip(tr("How the picture changes when another Teams input is chosen. The sound is not switched: "
                                    "Teams sends the same meeting sound on every input."));
        p.transitionRow = new QWidget;
        auto* trLay = new QHBoxLayout(p.transitionRow);
        trLay->setContentsMargins(0, 0, 0, 0);
        trLay->addWidget(p.transition, 1);
        trLay->addWidget(p.mixMs);
        form->addRow(tr("Transition"), p.transitionRow);
        p.audioFrom = new QComboBox;
        p.audioFrom->setToolTip(tr("Teams sends the same meeting sound on all its hardware outputs, so the sound comes "
                                   "from one input and does not change with the picture. If that input has no sound, the "
                                   "next one with sound takes over until it delivers again."));
        form->addRow(tr("Sound from"), p.audioFrom);

        p.monitor = new QComboBox;
        p.monitor->addItem(tr("(none)"), QString());
        bool found = c.monitor.empty();
        for (size_t m = 0; m < monitors.size(); ++m) {
            const auto& mi = monitors[m];
            QString label = QStringLiteral("%1: %2 (%3×%4, %5 Hz)")
                                .arg(QString::fromStdWString(mi.device).section(QLatin1Char('Y'), -1))
                                .arg(mi.friendlyName.empty() ? QString::fromStdWString(mi.device)
                                                             : QString::fromStdWString(mi.friendlyName))
                                .arg(mi.width)
                                .arg(mi.height)
                                .arg(mi.refreshHz);
            if (mi.primary)
                label += tr(" – main screen");
            p.monitor->addItem(label, QString::fromStdWString(mi.device));
            found = found || mi.device == c.monitor;
        }
        if (!found)
            p.monitor->addItem(tr("%1 (not connected)").arg(QString::fromStdWString(c.monitor)),
                               QString::fromStdWString(c.monitor));
        p.monitor->setCurrentIndex(std::max(0, p.monitor->findData(QString::fromStdWString(c.monitor))));
        auto* identify = new QPushButton(tr("Identify"));
        identify->setToolTip(tr("Shows the output number on the monitor for a few seconds."));
        auto* monRow = new QHBoxLayout;
        monRow->addWidget(p.monitor, 1);
        monRow->addWidget(identify);
        form->addRow(tr("Monitor"), monRow);

        p.audio = new QComboBox;
        p.audio->addItem(tr("(no audio)"), QString());
        bool aFound = c.audioDevice.empty();
        for (const auto& a : audio) {
            p.audio->addItem(QString::fromStdWString(a.name), QString::fromStdWString(a.id));
            aFound = aFound || a.id == c.audioDevice;
        }
        if (!aFound)
            p.audio->addItem(tr("(audio device not available)"), QString::fromStdWString(c.audioDevice));
        p.audio->setCurrentIndex(std::max(0, p.audio->findData(QString::fromStdWString(c.audioDevice))));
        p.audio->setToolTip(tr("Usually the HDMI audio of the same monitor."));
        p.delay = new QSpinBox;
        p.delay->setRange(20, 500);
        p.delay->setSingleStep(10);
        p.delay->setSuffix(QStringLiteral(" ms"));
        p.delay->setValue(c.audioDelayMs);
        p.delay->setToolTip(tr("Audio buffer. Larger values are more robust, smaller values keep the sound closer "
                               "to the picture."));
        auto* audioRow = new QHBoxLayout;
        audioRow->addWidget(p.audio, 1);
        audioRow->addWidget(p.delay);
        form->addRow(tr("Audio"), audioRow);

        p.scaling = new QComboBox;
        p.scaling->addItem(tr("Fit (black bars)"));
        p.scaling->addItem(tr("Fill (crop)"));
        p.scaling->addItem(tr("Stretch"));
        p.scaling->addItem(tr("Fit to height (always side bars)"));
        p.scaling->setCurrentIndex(int(c.scaling));
        p.scaling->setToolTip(tr("Portrait pictures with black sides are always fitted, also with Fill or Stretch. "
                                 "Teams itself crops a smartphone video held upright to 16:9: hold the phone horizontally."));
        p.idle = new QComboBox;
        p.idle->addItem(tr("Black"));
        p.idle->addItem(tr("Test pattern"));
        p.idle->addItem(tr("Show desktop (hide output)"));
        p.idle->setCurrentIndex(int(c.idle));
        form->addRow(tr("Scaling"), p.scaling);
        form->addRow(tr("Without signal"), p.idle);

        p.status = new QLabel;
        p.status->setTextFormat(Qt::RichText);
        p.status->setOpenExternalLinks(true); // link to the NDI Runtime download
        p.details = new QLabel;
        p.details->setObjectName(QStringLiteral("hint"));
        p.details->setWordWrap(true);
        p.startStop = new QPushButton;
        p.startStop->setToolTip(tr("Shows or hides this output on its monitor. Teams keeps the device either way."));
        auto* statusRow = new QHBoxLayout;
        statusRow->addWidget(p.status, 1);
        statusRow->addWidget(p.startStop);
        form->addRow(tr("Status"), statusRow);
        connect(p.startStop, &QPushButton::clicked, this, [this, i] { setRunning(i, !m_running[size_t(i)]); });
        form->addRow(QString(), p.details);
        box->setVisible(i < m_count);
        gridLay->addWidget(box, i / 2, i % 2);

        auto changed = [this] {
            if (!m_building)
                applyOutputs();
        };
        connect(p.name, &QLineEdit::editingFinished, this, changed);
        connect(p.enabled, &QCheckBox::toggled, this, changed);
        connect(p.monitor, QOverload<int>::of(&QComboBox::currentIndexChanged), this, changed);
        connect(p.audio, QOverload<int>::of(&QComboBox::currentIndexChanged), this, changed);
        connect(p.delay, &QSpinBox::editingFinished, this, changed);
        connect(p.scaling, QOverload<int>::of(&QComboBox::currentIndexChanged), this, changed);
        connect(p.idle, QOverload<int>::of(&QComboBox::currentIndexChanged), this, changed);
        connect(identify, &QPushButton::clicked, this, [this, i] { m_engines[size_t(i)]->identify(); });
        connect(p.inputs, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, i](int n) {
            if (m_building)
                return;
            m_mixers[size_t(i)].inputs = n;
            if (m_mixers[size_t(i)].program >= n)
                selectProgram(i, n - 1);
            rebuildSources(i);
            updateInputLimits();
            applyOutputs();
        });
        connect(p.names, &QPushButton::clicked, this, [this, i] { editInputNames(i); });
        fillActiveSpeakerSources(i);
        connect(p.asEnabled, &QCheckBox::toggled, this, [this, i] { activeSpeakerFromPanel(i); });
        connect(p.asSource, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, i] { activeSpeakerFromPanel(i); });
        connect(p.asDelay, &QSpinBox::editingFinished, this, [this, i] { activeSpeakerFromPanel(i); });
        connect(p.asSearch, &QPushButton::clicked, this, [this, i] {
            if (NdiLib::instance().available()) {
                QApplication::setOverrideCursor(Qt::WaitCursor);
                NdiFinder::instance().refresh(1500);
                QApplication::restoreOverrideCursor();
            }
            fillActiveSpeakerSources(i);
        });
        connect(p.transition, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, i](int t) {
            if (m_building)
                return;
            m_mixers[size_t(i)].mix = t == 1;
            m_panels[size_t(i)].mixMs->setEnabled(t == 1);
            applyOutputs();
        });
        connect(p.audioFrom, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, i](int idx) {
            if (m_building || idx < 0)
                return;
            m_mixers[size_t(i)].audioInput = m_panels[size_t(i)].audioFrom->itemData(idx).toInt();
            applyOutputs();
        });
        connect(p.mixMs, &QSpinBox::editingFinished, this, [this, i] {
            m_mixers[size_t(i)].mixMs = m_panels[size_t(i)].mixMs->value();
            applyOutputs();
        });
        rebuildSources(i);
    }
    gridLay->setRowStretch(kOutputs / 2, 1);
    auto* scroll = new QScrollArea;
    scroll->setWidget(grid);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    lay->addWidget(scroll, 1);

    // resource usage of the tool, of Teams and of the whole computer
    m_resources = new QLabel;
    m_resources->setObjectName(QStringLiteral("resources"));
    m_resources->setTextFormat(Qt::RichText);
    m_resources->setToolTip(tr("Measured once per second while this window is open. Tool: this program with all "
                               "outputs. Teams: the Teams processes that use a virtual device (the device runs "
                               "inside Teams). Shared: memory for the pictures of the Teams inputs. GPU: 3D engine "
                               "load and video memory as in the Task Manager."));
    lay->addWidget(m_resources);

    auto* bottom = new QHBoxLayout;
    auto* refresh = new QPushButton(tr("Refresh monitors and audio devices"));
    bottom->addWidget(refresh);
    bottom->addStretch(1);
    // presets: program routing of all outputs (also via the REST API / Companion)
    m_presetCombo = new QComboBox;
    m_presetCombo->setMinimumWidth(160);
    m_presetCombo->setToolTip(tr("A preset stores which Teams input every output shows."));
    auto* recall = new QPushButton(tr("Recall"));
    auto* savePreset = new QPushButton(tr("Save as preset..."));
    auto* deletePreset = new QPushButton(tr("Delete"));
    bottom->addWidget(new QLabel(tr("Presets")));
    bottom->addWidget(m_presetCombo);
    bottom->addWidget(recall);
    bottom->addWidget(savePreset);
    bottom->addWidget(deletePreset);
    lay->addLayout(bottom);
    rebuildPresetCombo();
    connect(recall, &QPushButton::clicked, this, [this] {
        if (m_presetCombo->currentIndex() >= 0)
            apiRecallPreset(m_presetCombo->currentData().toInt());
    });
    connect(savePreset, &QPushButton::clicked, this, [this] {
        bool okPressed = false;
        const QString name = QInputDialog::getText(this, tr("Save preset"), tr("Name of the preset"),
                                                   QLineEdit::Normal, m_presetCombo->currentText(), &okPressed);
        if (okPressed)
            apiSavePreset(name.trimmed());
    });
    connect(deletePreset, &QPushButton::clicked, this, [this] {
        if (m_presetCombo->currentIndex() >= 0)
            apiDeletePreset(m_presetCombo->currentData().toInt());
    });

    connect(m_countSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int n) {
        if (m_building)
            return;
        m_count = n;
        enforceInputBudget();
        for (int i = 0; i < kOutputs; ++i)
            if (m_panels[size_t(i)].name)
                m_panels[size_t(i)].name->parentWidget()->setVisible(i < n);
        updateInputLimits();
        applyOutputs();
    });
    connect(m_formatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        m_formats = m_formatCombo->currentData().toString();
        applyOutputs();
        m_restartHint->setVisible(true);
    });
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshDevices);

    QWidget* old = takeCentralWidget();
    setCentralWidget(central);
    delete old;
    m_building = false;
    updateInputLimits();
    updateRegistrationBanner();
    updateRunButtons();
    updateStatus();
    if (m_monitor)
        updateResources();
}

// ------------------------------------------------------------------ mixer: Teams inputs per HDMI output
int MainWindow::inputsUsed() const
{
    int n = 0;
    for (int i = 0; i < m_count; ++i)
        n += m_mixers[size_t(i)].inputs;
    return n;
}

void MainWindow::enforceInputBudget()
{
    // at most kMaxInputs over all outputs; every visible output keeps at least one
    int used = 0;
    for (int i = 0; i < m_count; ++i) {
        Mixer& mx = m_mixers[size_t(i)];
        const int allowed = kMaxInputs - used - (m_count - i - 1);
        mx.inputs = std::clamp(mx.inputs, 1, std::max(1, allowed));
        mx.program = std::clamp(mx.program, 0, mx.total() - 1);
        used += mx.inputs;
    }
}

void MainWindow::updateInputLimits()
{
    const int used = inputsUsed();
    const int left = kMaxInputs - used;
    if (m_inputsUsed)
        m_inputsUsed->setText(tr("Teams inputs: %1 of %2 used").arg(used).arg(kMaxInputs));
    if (m_countSpin) {
        const QSignalBlocker block(m_countSpin);
        m_countSpin->setMaximum(std::min(kOutputs, m_count + left));
        m_countSpin->setValue(m_count);
    }
    for (int i = 0; i < kOutputs; ++i) {
        Panel& p = m_panels[size_t(i)];
        if (!p.inputs)
            continue;
        const QSignalBlocker block(p.inputs);
        p.inputs->setMaximum(std::max(1, m_mixers[size_t(i)].inputs + left));
        p.inputs->setValue(m_mixers[size_t(i)].inputs);
    }
}

int MainWindow::firstDevice(int output) const
{
    int d = 1;
    for (int i = 0; i < output && i < m_count; ++i)
        d += m_mixers[size_t(i)].inputs;
    return d;
}

QString MainWindow::inputName(int output, int input) const
{
    const Mixer& mx = m_mixers[size_t(output)];
    if (input >= mx.inputs) {
        return QStringLiteral("Active Speaker (NDI)");
    }
    const QString custom = mx.names.value(input).trimmed();
    return custom.isEmpty() ? QStringLiteral("Input %1").arg(input + 1) : custom;
}

std::wstring MainWindow::teamsName(int output, int input) const
{
    const Mixer& mx = m_mixers[size_t(output)];
    const QString custom = mx.names.value(input).trimmed();
    if (!custom.isEmpty())
        return custom.toStdWString();
    const std::wstring& name = m_configs[size_t(output)].name;
    if (mx.inputs == 1)
        return name; // as before the mixer: the device carries the name of the output
    return name + L" \u00b7 Input " + std::to_wstring(input + 1);
}

QString MainWindow::waitingText(int output, int input) const
{
    const Mixer& mx = m_mixers[size_t(output)];
    if (isNdi(output, input)) {
        const size_t n = size_t(input - mx.inputs);
        const QString src = n < mx.ndi.size() ? mx.ndi[n].source : QString();
        return src.isEmpty() ? tr("Waiting for the Teams Active Speaker (NDI). In Teams turn on NDI for the meeting.")
                             : tr("Waiting for the NDI source \"%1\".").arg(src);
    }
    return tr("Waiting for Teams. In a meeting choose \"Send video to hardware\" and \"%1\".")
        .arg(QString::fromStdWString(teamsName(output, input)));
}

std::vector<std::wstring> MainWindow::deviceList() const
{
    // the virtual devices in Teams: inputs of output 1, then of output 2, ... (numbered 1..kMaxInputs)
    std::vector<std::wstring> names;
    for (int i = 0; i < m_count; ++i)
        for (int k = 0; k < m_mixers[size_t(i)].inputs; ++k)
            names.push_back(teamsName(i, k));
    return names;
}

void MainWindow::rebuildSources(int output)
{
    Panel& p = m_panels[size_t(output)];
    if (!p.mixerRow)
        return;
    const Mixer& mx = m_mixers[size_t(output)];
    for (QPushButton* b : p.sources)
        delete b;
    p.sources.clear();
    auto* lay = static_cast<QHBoxLayout*>(p.mixerRow->layout());
    while (QLayoutItem* item = lay->takeAt(0))
        delete item; // the stretch
    for (int k = 0; k < mx.total(); ++k) {
        auto* b = new QPushButton(QStringLiteral("%1 %2").arg(k + 1).arg(inputName(output, k)));
        b->setObjectName(QStringLiteral("source"));
        b->setCheckable(true);
        b->setChecked(k == mx.program);
        b->setProperty("signal", QStringLiteral("unknown"));
        if (k < mx.inputs)
            b->setToolTip(tr("%1 – device %2 in Teams").arg(QString::fromStdWString(teamsName(output, k))).arg(firstDevice(output) + k));
        else
            b->setToolTip(mx.ndi[0].source.isEmpty() ? tr("Teams Active Speaker of this computer over NDI")
                                                     : tr("NDI source: %1").arg(mx.ndi[0].source));
        connect(b, &QPushButton::clicked, this, [this, output, k] { selectProgram(output, k); });
        lay->addWidget(b);
        p.sources.push_back(b);
    }
    lay->addStretch(1);
    if (p.audioFrom) {
        const QSignalBlocker block(p.audioFrom);
        p.audioFrom->clear();
        p.audioFrom->addItem(tr("Automatic (first input with sound)"), -1);
        for (int k = 0; k < mx.total(); ++k)
            p.audioFrom->addItem(QStringLiteral("%1 %2").arg(k + 1).arg(inputName(output, k)), k);
        const int sel = p.audioFrom->findData(mx.audioInput < mx.total() ? mx.audioInput : -1);
        p.audioFrom->setCurrentIndex(std::max(0, sel));
    }
    // the source buttons, the transition and the sound source only matter with several inputs
    if (auto* form = qobject_cast<QFormLayout*>(p.mixerRow->parentWidget()->layout())) {
        form->setRowVisible(p.mixerRow, mx.total() > 1);
        form->setRowVisible(p.transitionRow, mx.total() > 1);
        if (p.audioFrom)
            form->setRowVisible(p.audioFrom, mx.total() > 1);
    }
}

void MainWindow::updateSourceButtons(int output, const OutputStatus* st)
{
    Panel& p = m_panels[size_t(output)];
    const Mixer& mx = m_mixers[size_t(output)];
    for (size_t k = 0; k < p.sources.size(); ++k) {
        QPushButton* b = p.sources[k];
        QString signal = QStringLiteral("unknown"); // paused: the inputs are not watched
        if (st && k < st->inputs.size() && st->inputs[k].ndi && !st->inputs[k].ndiActive)
            signal = QStringLiteral("unknown"); // NDI: connected only while used
        else if (st && k < st->inputs.size())
            signal = st->inputs[k].receiving ? QStringLiteral("live")
                     : st->inputs[k].teamsConnected ? QStringLiteral("connected")
                                                    : QStringLiteral("none");
        const QString label = QStringLiteral("%1 %2").arg(int(k) + 1).arg(inputName(output, int(k)));
        if (b->text() != label)
            b->setText(label);
        if (b->property("signal").toString() != signal) {
            b->setProperty("signal", signal);
            b->style()->unpolish(b);
            b->style()->polish(b);
        }
        b->setChecked(int(k) == mx.program);
    }
}

void MainWindow::selectProgram(int output, int input)
{
    Mixer& mx = m_mixers[size_t(output)];
    input = std::clamp(input, 0, mx.total() - 1);
    const bool changed = mx.program != input;
    mx.program = input;
    m_engines[size_t(output)]->setProgram(input);
    if (changed) {
        // the waiting picture names the Teams device of the input shown
        OutputConfig& c = m_configs[size_t(output)];
        c.waitingText = waitingText(output, input).toStdWString();
        OutputConfig run = c;
        run.enabled = engineWanted(output);
        m_engines[size_t(output)]->apply(run);
    }
    for (size_t k = 0; k < m_panels[size_t(output)].sources.size(); ++k)
        m_panels[size_t(output)].sources[k]->setChecked(int(k) == input);
    if (m_persist)
        QSettings().setValue(QStringLiteral("outputs/%1/program").arg(output + 1), input);
}

void MainWindow::editInputNames(int output)
{
    Mixer& mx = m_mixers[size_t(output)];
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Teams inputs of %1").arg(QString::fromStdWString(m_configs[size_t(output)].name)));
    auto* form = new QFormLayout(&dlg);
    auto* hint = new QLabel(tr("Names under which Teams offers the inputs. Leave empty for the default name. Teams "
                               "must be restarted to see changed names."));
    hint->setWordWrap(true);
    hint->setObjectName(QStringLiteral("hint"));
    form->addRow(hint);
    std::vector<QLineEdit*> edits;
    for (int k = 0; k < mx.inputs; ++k) {
        auto* e = new QLineEdit(mx.names.value(k));
        e->setMaxLength(40);
        // default name as placeholder
        const QString def = mx.inputs == 1 ? QString::fromStdWString(m_configs[size_t(output)].name)
                                           : QStringLiteral("%1 \u00b7 Input %2")
                                                 .arg(QString::fromStdWString(m_configs[size_t(output)].name))
                                                 .arg(k + 1);
        e->setPlaceholderText(def);
        form->addRow(tr("Input %1 (device %2)").arg(k + 1).arg(firstDevice(output) + k), e);
        edits.push_back(e);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    dlg.setMinimumWidth(420);
    if (dlg.exec() != QDialog::Accepted)
        return;
    QStringList names;
    for (QLineEdit* e : edits)
        names << e->text().trimmed();
    while (!names.isEmpty() && names.last().isEmpty())
        names.removeLast();
    mx.names = names;
    rebuildSources(output);
    applyOutputs();
}

// ------------------------------------------------------------------ input "Active Speaker (NDI)"
// Teams does not offer the active speaker as hardware output, only over NDI: one optional input per output
void MainWindow::fillActiveSpeakerSources(int output)
{
    Panel& p = m_panels[size_t(output)];
    if (!p.asSource)
        return;
    const Mixer& mx = m_mixers[size_t(output)];
    const QString current = mx.ndi.empty() ? QString() : mx.ndi[0].source;
    std::vector<std::string> found;
    if (NdiLib::instance().available() && !mx.ndi.empty()) // the network is only searched when the input is used
        found = NdiFinder::instance().sources();
    const QSignalBlocker block(p.asSource);
    p.asSource->clear();
    p.asSource->addItem(tr("Automatic: Active Speaker of this computer"), QString());
    bool others = false, have = current.isEmpty();
    for (const std::string& s : found) // sorted: Teams Active Speaker sources first
        if (classifyNdiSource(s) == NdiKind::TeamsActiveSpeaker) {
            p.asSource->addItem(QString::fromStdString(s), QString::fromStdString(s));
            have = have || QString::fromStdString(s) == current;
        }
    for (const std::string& s : found)
        if (classifyNdiSource(s) != NdiKind::TeamsActiveSpeaker) {
            if (!others)
                p.asSource->insertSeparator(p.asSource->count());
            others = true;
            p.asSource->addItem(QString::fromStdString(s), QString::fromStdString(s));
            have = have || QString::fromStdString(s) == current;
        }
    if (!have)
        p.asSource->addItem(current, current);
    p.asSource->setCurrentIndex(std::max(0, p.asSource->findData(current)));
}

void MainWindow::activeSpeakerFromPanel(int output)
{
    if (m_building)
        return;
    Panel& p = m_panels[size_t(output)];
    Mixer& mx = m_mixers[size_t(output)];
    const bool wasOn = !mx.ndi.empty();
    mx.ndi.clear();
    if (p.asEnabled->isChecked())
        mx.ndi.push_back({p.asSource->currentData().toString(), p.asDelay->value()});
    p.asSource->setEnabled(!mx.ndi.empty());
    p.asDelay->setEnabled(!mx.ndi.empty());
    p.asSearch->setEnabled(!mx.ndi.empty());
    if (mx.program >= mx.total())
        selectProgram(output, mx.total() - 1);
    if (mx.audioInput >= mx.total())
        mx.audioInput = -1;
    if (!wasOn && !mx.ndi.empty()) {
        fillActiveSpeakerSources(output);
        QTimer::singleShot(2500, this, [this, output] { fillActiveSpeakerSources(output); }); // first search
    }
    rebuildSources(output);
    applyOutputs();
}

QJsonObject MainWindow::apiNdiSources()
{
    const bool runtime = NdiLib::instance().available();
    QJsonArray list;
    if (runtime)
        for (const std::string& s : NdiFinder::instance().sources())
            list.append(QString::fromStdString(s));
    return QJsonObject{{QStringLiteral("runtime"), runtime},
                       {QStringLiteral("runtimeUrl"), QString::fromLatin1(kNdiRuntimeUrl)},
                       {QStringLiteral("toolsUrl"), QString::fromLatin1(kNdiToolsUrl)},
                       {QStringLiteral("sources"), list}};
}

QJsonObject MainWindow::apiActiveSpeaker(int output)
{
    if (output < 1 || output > m_count)
        return {};
    const Mixer& mx = m_mixers[size_t(output - 1)];
    const bool on = !mx.ndi.empty();
    QString received;
    if (on) {
        const OutputStatus st = m_engines[size_t(output - 1)]->status();
        if (size_t(mx.inputs) < st.inputs.size())
            received = QString::fromStdString(st.inputs[size_t(mx.inputs)].ndiSource);
    }
    return QJsonObject{{QStringLiteral("enabled"), on},
                       {QStringLiteral("source"), on ? mx.ndi[0].source : QString()},
                       {QStringLiteral("received"), received},
                       {QStringLiteral("delayMs"), on ? mx.ndi[0].delayMs : 0},
                       {QStringLiteral("input"), on ? mx.inputs + 1 : 0},
                       {QStringLiteral("runtime"), NdiLib::instance().available()}};
}

int MainWindow::apiSetActiveSpeaker(int output, const QJsonValue& enabled, const QJsonValue& source, int delayMs)
{
    if (output < 1 || output > m_count)
        return 404;
    Panel& p = m_panels[size_t(output - 1)];
    Mixer& mx = m_mixers[size_t(output - 1)];
    const bool on = enabled.isBool() ? enabled.toBool() : (!mx.ndi.empty() || source.isString() || delayMs >= 0);
    Mixer::Ndi n = mx.ndi.empty() ? Mixer::Ndi{} : mx.ndi[0];
    if (source.isString())
        n.source = source.toString().trimmed();
    if (delayMs >= 0)
        n.delayMs = std::clamp(delayMs, 0, 500);
    if (!p.asEnabled) { // no window (screenshots): settings only
        mx.ndi.clear();
        if (on)
            mx.ndi.push_back(n);
        applyOutputs();
        return 0;
    }
    {
        const QSignalBlocker b1(p.asEnabled), b2(p.asDelay);
        p.asEnabled->setChecked(on);
        p.asDelay->setValue(n.delayMs);
    }
    mx.ndi.clear();
    if (on)
        mx.ndi.push_back(n);
    fillActiveSpeakerSources(output - 1); // shows the source, also one not found (yet)
    activeSpeakerFromPanel(output - 1);
    return 0;
}

// ------------------------------------------------------------------ presets
void MainWindow::loadPresets()
{
    QSettings s;
    m_presets.clear();
    const QJsonArray list = QJsonDocument::fromJson(s.value(QStringLiteral("presets/list")).toByteArray()).array();
    for (const QJsonValue& v : list) {
        const QJsonObject o = v.toObject();
        Preset p;
        p.id = o.value(QStringLiteral("id")).toInt();
        p.name = o.value(QStringLiteral("name")).toString();
        for (const QJsonValue& r : o.value(QStringLiteral("program")).toArray())
            p.program.push_back(r.toInt());
        if (p.id > 0)
            m_presets.push_back(p);
    }
    m_nextPresetId = std::max(1, s.value(QStringLiteral("presets/nextId"), 1).toInt());
    for (const Preset& p : m_presets)
        m_nextPresetId = std::max(m_nextPresetId, p.id + 1);
}

void MainWindow::savePresets()
{
    rebuildPresetCombo();
    if (!m_persist)
        return;
    QJsonArray list;
    for (const Preset& p : m_presets) {
        QJsonArray prog;
        for (int v : p.program)
            prog.append(v);
        list.append(QJsonObject{{QStringLiteral("id"), p.id}, {QStringLiteral("name"), p.name},
                                {QStringLiteral("program"), prog}});
    }
    QSettings s;
    s.setValue(QStringLiteral("presets/list"), QJsonDocument(list).toJson(QJsonDocument::Compact));
    s.setValue(QStringLiteral("presets/nextId"), m_nextPresetId);
}

void MainWindow::rebuildPresetCombo()
{
    if (!m_presetCombo)
        return;
    const int current = m_presetCombo->currentData().toInt();
    const QSignalBlocker block(m_presetCombo);
    m_presetCombo->clear();
    for (const Preset& p : m_presets)
        m_presetCombo->addItem(p.name, p.id);
    m_presetCombo->setCurrentIndex(std::max(0, m_presetCombo->findData(current)));
}

// ------------------------------------------------------------------ REST API
void MainWindow::startApi()
{
    if (!m_api)
        return;
    m_api->stop();
    if (!m_persist || !m_app.apiEnabled)
        return;
    if (!m_api->start(quint16(m_app.apiPort), m_app.apiNetwork, m_app.apiToken))
        statusBar()->showMessage(
            tr("Remote control could not start on port %1: %2").arg(m_app.apiPort).arg(m_api->errorString()), 15000);
}

QJsonObject MainWindow::apiState()
{
    QJsonArray outputs;
    for (int i = 0; i < m_count; ++i) {
        const OutputConfig& c = m_configs[size_t(i)];
        const Mixer& mx = m_mixers[size_t(i)];
        const OutputStatus st = m_engines[size_t(i)]->status();
        const bool running = m_running[size_t(i)] && engineWanted(i);
        QJsonArray inputs;
        for (int k = 0; k < mx.total(); ++k) {
            QJsonObject in{{QStringLiteral("id"), k + 1}, {QStringLiteral("name"), inputName(i, k)}};
            if (k < mx.inputs) {
                in.insert(QStringLiteral("type"), QStringLiteral("teams"));
                in.insert(QStringLiteral("teamsName"), QString::fromStdWString(teamsName(i, k)));
                in.insert(QStringLiteral("deviceIndex"), firstDevice(i) + k);
            } else {
                const Mixer::Ndi& n = mx.ndi[size_t(k - mx.inputs)];
                in.insert(QStringLiteral("type"), QStringLiteral("ndi"));
                in.insert(QStringLiteral("activeSpeaker"), true);
                in.insert(QStringLiteral("source"), n.source);
                in.insert(QStringLiteral("delayMs"), n.delayMs);
            }
            if (running && size_t(k) < st.inputs.size()) {
                const InputStatus& is = st.inputs[size_t(k)];
                in.insert(QStringLiteral("signal"), is.receiving);
                in.insert(QStringLiteral("connected"), is.teamsConnected);
                in.insert(QStringLiteral("mode"), QString::fromStdString(is.mode));
                if (!is.error.empty())
                    in.insert(QStringLiteral("error"), QString::fromStdWString(is.error));
            } else {
                in.insert(QStringLiteral("signal"), false);
                in.insert(QStringLiteral("connected"), false);
                in.insert(QStringLiteral("mode"), QString());
            }
            inputs.append(in);
        }
        outputs.append(QJsonObject{
            {QStringLiteral("id"), i + 1},
            {QStringLiteral("name"), QString::fromStdWString(c.name)},
            {QStringLiteral("enabled"), c.enabled},
            {QStringLiteral("running"), running},
            {QStringLiteral("onAir"), running && st.receiving},
            {QStringLiteral("program"), mx.program + 1},
            {QStringLiteral("programName"), inputName(i, mx.program)},
            {QStringLiteral("transition"), QJsonObject{{QStringLiteral("type"), mx.mix ? QStringLiteral("mix") : QStringLiteral("cut")},
                                                       {QStringLiteral("durationMs"), mx.mixMs}}},
            {QStringLiteral("audio"), QJsonObject{
                 {QStringLiteral("setting"), mx.audioInput >= 0 && mx.audioInput < mx.total() ? QJsonValue(mx.audioInput + 1)
                                                                                         : QJsonValue(QStringLiteral("auto"))},
                 {QStringLiteral("source"), running && st.audioInput >= 0 ? st.audioInput + 1 : 0},
                 {QStringLiteral("fallback"), running && st.audioFallback}}},
            {QStringLiteral("inputs"), inputs}});
    }
    return QJsonObject{{QStringLiteral("outputs"), outputs},
                       {QStringLiteral("inputsUsed"), inputsUsed()},
                       {QStringLiteral("inputsMax"), kMaxInputs},
                       {QStringLiteral("ndiRuntime"), NdiLib::instance().available()}};
}

bool MainWindow::apiSetProgram(int output, int input)
{
    if (output < 1 || output > m_count || input < 1 || input > m_mixers[size_t(output - 1)].total())
        return false;
    selectProgram(output - 1, input - 1);
    return true;
}

bool MainWindow::apiSetRunning(int output, bool running)
{
    if (output < 1 || output > m_count)
        return false;
    const OutputConfig c = configFromPanel(output - 1);
    if (running && (!c.enabled || c.monitor.empty()))
        return false;
    setRunning(output - 1, running);
    return true;
}

void MainWindow::apiSetAllRunning(bool running) { setAllRunning(running); }

bool MainWindow::apiSetAudioSource(int output, int input)
{
    if (output < 1 || output > m_count || input < 0 || input > m_mixers[size_t(output - 1)].total())
        return false;
    Mixer& mx = m_mixers[size_t(output - 1)];
    mx.audioInput = input - 1; // 0 = automatic
    Panel& p = m_panels[size_t(output - 1)];
    if (p.audioFrom) {
        const QSignalBlocker block(p.audioFrom);
        p.audioFrom->setCurrentIndex(std::max(0, p.audioFrom->findData(mx.audioInput)));
    }
    applyOutputs();
    return true;
}

bool MainWindow::apiSetTransition(int output, bool mix, int durationMs)
{
    if (output < 1 || output > m_count)
        return false;
    Mixer& mx = m_mixers[size_t(output - 1)];
    mx.mix = mix;
    if (durationMs > 0)
        mx.mixMs = std::clamp(durationMs, 100, 5000);
    Panel& p = m_panels[size_t(output - 1)];
    if (p.transition) {
        const QSignalBlocker b1(p.transition), b2(p.mixMs);
        p.transition->setCurrentIndex(mix ? 1 : 0);
        p.mixMs->setValue(mx.mixMs);
        p.mixMs->setEnabled(mix);
    }
    applyOutputs();
    return true;
}

QJsonArray MainWindow::apiPresets()
{
    QJsonArray list;
    for (const Preset& p : m_presets) {
        QJsonArray routing;
        for (size_t i = 0; i < p.program.size(); ++i)
            if (p.program[i] > 0)
                routing.append(QJsonObject{{QStringLiteral("output"), int(i) + 1}, {QStringLiteral("input"), p.program[i]}});
        list.append(QJsonObject{{QStringLiteral("id"), p.id}, {QStringLiteral("name"), p.name},
                                {QStringLiteral("routing"), routing}});
    }
    return list;
}

QJsonObject MainWindow::apiSavePreset(const QString& name)
{
    Preset p;
    p.name = name.isEmpty() ? tr("Preset %1").arg(m_nextPresetId) : name.left(60);
    for (int i = 0; i < kOutputs; ++i)
        p.program.push_back(i < m_count ? m_mixers[size_t(i)].program + 1 : 0);
    // same name: the preset is updated and keeps its number
    auto it = std::find_if(m_presets.begin(), m_presets.end(), [&](const Preset& x) { return x.name == p.name; });
    if (it != m_presets.end()) {
        p.id = it->id;
        *it = p;
    } else {
        p.id = m_nextPresetId++;
        m_presets.push_back(p);
    }
    savePresets();
    if (m_presetCombo)
        m_presetCombo->setCurrentIndex(m_presetCombo->findData(p.id));
    statusBar()->showMessage(tr("Preset \"%1\" saved").arg(p.name), 5000);
    return QJsonObject{{QStringLiteral("id"), p.id}, {QStringLiteral("name"), p.name}};
}

bool MainWindow::apiRecallPreset(int id)
{
    auto it = std::find_if(m_presets.begin(), m_presets.end(), [id](const Preset& x) { return x.id == id; });
    if (it == m_presets.end())
        return false;
    for (int i = 0; i < m_count && size_t(i) < it->program.size(); ++i) {
        const int input = it->program[size_t(i)];
        if (input >= 1 && input <= m_mixers[size_t(i)].total())
            selectProgram(i, input - 1);
    }
    statusBar()->showMessage(tr("Preset \"%1\" recalled").arg(it->name), 5000);
    return true;
}

bool MainWindow::apiDeletePreset(int id)
{
    auto it = std::find_if(m_presets.begin(), m_presets.end(), [id](const Preset& x) { return x.id == id; });
    if (it == m_presets.end())
        return false;
    m_presets.erase(it);
    savePresets();
    return true;
}

// ------------------------------------------------------------------ start / pause
bool MainWindow::engineWanted(int i) const
{
    const OutputConfig& c = m_configs[size_t(i)];
    // no outputs for screenshots; paused outputs show nothing (Teams keeps the device and may go on sending)
    return c.enabled && i < m_count && !c.monitor.empty() && m_persist && m_running[size_t(i)];
}

void MainWindow::setRunning(int i, bool on)
{
    m_configs[size_t(i)] = configFromPanel(i);
    m_running[size_t(i)] = on;
    OutputConfig run = m_configs[size_t(i)];
    run.enabled = engineWanted(i);
    m_engines[size_t(i)]->apply(run);
    updateRunButtons();
    updateKeyboardHook();
    updateStatus();
}

void MainWindow::setAllRunning(bool on)
{
    for (int i = 0; i < kOutputs; ++i) {
        m_configs[size_t(i)] = configFromPanel(i);
        m_running[size_t(i)] = on && i < m_count;
        OutputConfig run = m_configs[size_t(i)];
        run.enabled = engineWanted(i);
        m_engines[size_t(i)]->apply(run);
    }
    updateRunButtons();
    updateKeyboardHook();
    updateStatus();
}

void MainWindow::updateRunButtons()
{
    bool anyStartable = false, anyRunning = false;
    for (int i = 0; i < kOutputs; ++i) {
        const OutputConfig& c = m_configs[size_t(i)];
        const bool usable = i < m_count && c.enabled && !c.monitor.empty();
        const bool running = m_running[size_t(i)] && usable;
        anyStartable = anyStartable || (usable && !running);
        anyRunning = anyRunning || running;
        if (QPushButton* b = m_panels[size_t(i)].startStop) {
            b->setText(running ? tr("Stop output") : tr("Start output"));
            b->setEnabled(usable);
        }
    }
    if (m_startAll)
        m_startAll->setEnabled(anyStartable);
    if (m_pauseAll)
        m_pauseAll->setEnabled(anyRunning);
    if (m_trayStartAll)
        m_trayStartAll->setEnabled(anyStartable);
    if (m_trayPauseAll)
        m_trayPauseAll->setEnabled(anyRunning);
}

void MainWindow::updateKeyboardHook()
{
    // hook only while an output runs; no keyboard monitoring when everything is paused
    bool running = false;
    for (int i = 0; i < m_count; ++i)
        running = running || engineWanted(i);
    if (running && !g_escHook) {
        g_escTarget = this;
        g_escHook = SetWindowsHookExW(WH_KEYBOARD_LL, escHookProc, GetModuleHandleW(nullptr), 0);
    } else if (!running && g_escHook) {
        UnhookWindowsHookEx(g_escHook);
        g_escHook = nullptr;
    }
}

void MainWindow::escapePressed()
{
    // Esc always pauses all outputs while at least one is running, on whatever monitor it is
    bool anyRunning = false;
    for (int i = 0; i < m_count; ++i)
        anyRunning = anyRunning || engineWanted(i);
    if (!anyRunning)
        return;
    setAllRunning(false);
    showFromTray();
    forceForeground(reinterpret_cast<HWND>(winId()));
    statusBar()->showMessage(tr("Outputs paused (Esc)"), 10000);
}

void MainWindow::refreshDevices()
{
    // keep the current choices, rebuild the lists
    for (int i = 0; i < kOutputs; ++i)
        m_configs[size_t(i)] = configFromPanel(i);
    buildUi();
}

OutputConfig MainWindow::configFromPanel(int i) const
{
    OutputConfig c = m_configs[size_t(i)];
    const Panel& p = m_panels[size_t(i)];
    if (!p.name)
        return c;
    QString name = p.name->text().trimmed();
    if (name.isEmpty())
        name = QStringLiteral("HDMI Out %1").arg(i + 1);
    c.name = name.toStdWString();
    c.enabled = p.enabled->isChecked();
    c.monitor = p.monitor->currentData().toString().toStdWString();
    c.audioDevice = p.audio->currentData().toString().toStdWString();
    c.audioDelayMs = p.delay->value();
    c.scaling = Scaling(p.scaling->currentIndex());
    c.idle = IdlePicture(p.idle->currentIndex());
    c.processing = Processing(m_app.processing);
    const Mixer& mx = m_mixers[size_t(i)];
    c.devices.clear();
    for (int k = 0; k < mx.inputs; ++k)
        c.devices.push_back(firstDevice(i) + k);
    c.mixMs = mx.mix ? mx.mixMs : 0;
    c.audioInput = mx.audioInput < mx.total() ? mx.audioInput : -1;
    c.ndi.clear();
    for (const Mixer::Ndi& n : mx.ndi)
        c.ndi.push_back({n.source.toStdString(), n.delayMs});
    return c;
}

void MainWindow::applyOutputs()
{
    for (int i = 0; i < kOutputs; ++i)
        m_configs[size_t(i)] = configFromPanel(i);
    for (int i = 0; i < kOutputs; ++i) {
        OutputConfig& c = m_configs[size_t(i)];
        // the waiting picture names the Teams device of the input shown
        c.waitingText = waitingText(i, m_mixers[size_t(i)].program).toStdWString();
        OutputConfig run = c;
        run.enabled = engineWanted(i);
        m_engines[size_t(i)]->apply(run);
    }
    const std::vector<std::wstring> names = deviceList();
    if (m_persist)
        writeDeviceList(names, m_formats.toStdWString(), m_app.deviceLog);
    if (m_restartHint && joinNames(names) != m_namesAtTeamsStart)
        m_restartHint->setVisible(true);
    for (int i = 0; i < m_count; ++i)
        if (m_panels[size_t(i)].mixerRow)
            for (size_t k = 0; k < m_panels[size_t(i)].sources.size() && int(k) < m_mixers[size_t(i)].inputs; ++k)
                m_panels[size_t(i)].sources[k]->setToolTip(
                    tr("%1 – device %2 in Teams").arg(QString::fromStdWString(teamsName(i, int(k)))).arg(firstDevice(i) + int(k)));
    // two outputs on one monitor
    for (int i = 0; i < m_count; ++i)
        for (int j = i + 1; j < m_count; ++j)
            if (!m_configs[size_t(i)].monitor.empty() && m_configs[size_t(i)].monitor == m_configs[size_t(j)].monitor
                && m_configs[size_t(i)].enabled && m_configs[size_t(j)].enabled)
                statusBar()->showMessage(tr("Outputs %1 and %2 use the same monitor.").arg(i + 1).arg(j + 1), 8000);
    saveSettings();
    updateRunButtons();
    updateKeyboardHook();
}

void MainWindow::updateRegistrationBanner()
{
    if (!m_banner)
        return;
    const RegistrationInfo r = registrationInfo();
    switch (r.state) {
    case Registration::Registered:
        if (r.desktopVideo.empty())
            m_banner->setText(tr("<b>Virtual device installed.</b> Teams sees %n output(s).", nullptr, m_count));
        else
            m_banner->setText(tr("<b>Virtual device installed.</b> Teams sees %n output(s) in addition to the "
                                 "Blackmagic devices of Desktop Video.",
                                 nullptr, m_count));
        m_banner->setProperty("state", QStringLiteral("ok"));
        break;
    case Registration::OtherDriver:
        m_banner->setText(tr("<b>Blackmagic Desktop Video has registered itself again</b> (for example after an "
                             "update). Teams currently only sees the Blackmagic devices. Click "
                             "<i>Re-activate virtual device</i> to offer the HDMI outputs as well."));
        m_banner->setProperty("state", QStringLiteral("error"));
        break;
    case Registration::NotRegistered:
        m_banner->setText(tr("<b>The virtual device is not registered.</b> Please run the installer again."));
        m_banner->setProperty("state", QStringLiteral("error"));
        break;
    }
    if (m_reactivate)
        m_reactivate->setVisible(r.state != Registration::Registered);
    m_banner->style()->unpolish(m_banner);
    m_banner->style()->polish(m_banner);
}

void MainWindow::updateStatus()
{
    const bool shown = windowShown();
    for (int i = 0; shown && i < m_count; ++i) {
        Panel& p = m_panels[size_t(i)];
        if (!p.status)
            continue;
        const OutputConfig& c = m_configs[size_t(i)];
        const OutputStatus st = m_engines[size_t(i)]->status();
        QString text, details;
        if (!c.enabled) {
            text = tr("<span style='color:#8c8c92'>Off</span>");
        } else if (c.monitor.empty()) {
            text = tr("<span style='color:#e0a040'>Choose a monitor</span>");
        } else if (!m_running[size_t(i)]) {
            text = tr("<span style='color:#e0a040'>Paused – press <i>Start output</i> to show the output</span>");
        } else if (!st.monitorError.empty()) {
            text = tr("<span style='color:#e06060'>Monitor not connected</span>");
        } else if (st.receiving) {
            text = tr("<span style='color:#5ac48a'>● On air</span> %1 · %2×%3 · %4")
                       .arg((m_mixers[size_t(i)].total() > 1 ? inputName(i, m_mixers[size_t(i)].program) + QStringLiteral(" · ")
                                                             : QString())
                            + QString::fromStdString(st.mode))
                       .arg(st.width)
                       .arg(st.height)
                       .arg(pixelFormatText(st.pixelFormat));
            details = tr("%1 · %2 fps shown · %3 frames from Teams · %4 dropped")
                          .arg(st.cpuPath ? QStringLiteral("CPU") : QStringLiteral("GPU"))
                          .arg(st.fps, 0, 'f', 0)
                          .arg(st.framesReceived)
                          .arg(st.framesDropped + st.framesSkipped);
            if (st.boosted)
                details += tr(" · priority raised");
            if (size_t(st.program) < st.inputs.size()) {
                const InputStatus& pi = st.inputs[size_t(st.program)];
                if (pi.activeLeft >= 0 && pi.activeRight >= pi.activeLeft && pi.activeRight - pi.activeLeft + 1 < st.width)
                    details += tr(" · picture %1 of %2 pixels wide").arg(pi.activeRight - pi.activeLeft + 1).arg(st.width);
            }
            if (st.portrait)
                text += QStringLiteral(" · ") + tr("Portrait – fitted");
        } else if (isNdi(i, m_mixers[size_t(i)].program)) {
            const QString err = size_t(st.program) < st.inputs.size() ? QString::fromStdWString(st.inputs[size_t(st.program)].error) : QString();
            if (err == QLatin1String("NDI Runtime not installed"))
                text = tr("<span style='color:#e06060'>NDI Runtime not installed</span> – install the <a href='%1'>NDI Runtime</a> or the free <a href='%2'>NDI Tools</a> (they include it), then restart this program")
                           .arg(QString::fromLatin1(kNdiRuntimeUrl), QString::fromLatin1(kNdiToolsUrl));
            else if (st.teamsConnected)
                text = tr("<span style='color:#e0a040'>NDI source connected, no picture yet</span>");
            else
                text = tr("<span style='color:#8c8c92'>Connecting to the Active Speaker (NDI)</span>");
            if (!err.isEmpty() && err != QLatin1String("NDI Runtime not installed"))
                details = tr("NDI: %1").arg(err);
        } else if (st.teamsConnected) {
            text = tr("<span style='color:#e0a040'>Teams connected, no picture yet</span> %1")
                       .arg(QString::fromStdString(st.mode));
        } else {
            text = tr("<span style='color:#8c8c92'>Ready – waiting for Teams</span>");
        }
        if (st.teamsConnected && !st.writerExe.empty())
            details += (details.isEmpty() ? QString() : QStringLiteral(" · ")) + QString::fromStdWString(st.writerExe);
        if (st.audioChannels > 0)
            details += (details.isEmpty() ? QString() : QStringLiteral(" · "))
                       + tr("Audio: %n channel(s) from Teams", nullptr, st.audioChannels)
                       + (m_mixers[size_t(i)].total() > 1 && st.audioInput >= 0
                              ? QStringLiteral(" · ") + tr("Sound: %1").arg(inputName(i, st.audioInput))
                                    + (st.audioFallback ? tr(" (fallback)") : QString())
                              : QString());
        if (!st.audioError.empty())
            details += (details.isEmpty() ? QString() : QStringLiteral(" · ")) + tr("Audio: %1").arg(QString::fromStdWString(st.audioError));
        if (!st.renderError.empty())
            details += (details.isEmpty() ? QString() : QStringLiteral(" · ")) + tr("Output: %1").arg(QString::fromStdWString(st.renderError));
        if (p.status->text() != text) // no repaint when nothing changed
            p.status->setText(text);
        if (p.details->text() != details)
            p.details->setText(details);
        updateSourceButtons(i, engineWanted(i) ? &st : nullptr);
    }
    if (m_tray) {
        int onAir = 0;
        for (int i = 0; i < m_count; ++i)
            onAir += m_engines[size_t(i)]->status().receiving ? 1 : 0;
        QString tip = onAir ? tr("Teams-to-HDMIOutput-Tool – %n output(s) on air", nullptr, onAir)
                            : QStringLiteral("Teams-to-HDMIOutput-Tool");
        if (!m_trayResources.isEmpty())
            tip += QLatin1Char('\n') + m_trayResources;
        if (m_tray->toolTip() != tip)
            m_tray->setToolTip(tip);
    }
    updateKeyboardHook(); // output windows appear and disappear with the signal (idle picture "Show desktop")
}

// ------------------------------------------------------------------ diagnostics
QJsonObject MainWindow::apiSnapshot(int output)
{
    if (output < 1 || output > m_count)
        return {};
    const int o = output - 1;
    const int input = m_mixers[size_t(o)].program;
    if (isNdi(o, input))
        return {}; // only the pictures of Teams inputs
    const int device = firstDevice(o) + input;
    // only an existing mapping (Teams or a running output made it): never create an empty one here
    wchar_t name[128];
    shm::mappingName(name, 128, device);
    HANDLE probe = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    if (!probe)
        return {};
    CloseHandle(probe);
    shm::Mapping map;
    if (!map.open(device))
        return {};
    shm::DeviceBlock* b = map.block();
    std::vector<uint8_t> raw;
    shm::VideoSlot s{};
    for (int attempt = 0; attempt < 5; ++attempt) {
        const int slot = int(b->latestSlot % shm::kSlots);
        s = b->videoSlots[slot];
        if (b->latestSeq <= 0 || (s.seq & 1) || !s.width || !s.height || s.width > 8192
            || uint64_t(s.rowBytes) * s.height > shm::kSlotBytes)
            return {};
        uint32_t committed = 0;
        if (!shm::commitSlot(map.base, slot, uint64_t(s.rowBytes) * s.height, committed))
            return {};
        raw.assign(shm::videoSlotData(map.base, slot), shm::videoSlotData(map.base, slot) + size_t(s.rowBytes) * s.height);
        if (b->videoSlots[slot].seq == s.seq)
            break; // not overwritten while copying (seqlock)
        raw.clear();
    }
    if (raw.empty())
        return {};
    const int w = int(s.width), h = int(s.height);
    QImage img(w, h, QImage::Format_RGB32); // BGRA in memory
    if (!convertToBgra(raw.data(), s.format, w, h, int(s.rowBytes), img.bits(), int(img.bytesPerLine())))
        return {};
    const ActiveArea area = findActiveArea(raw.data(), s.format, w, h, int(s.rowBytes));
    const int active = !area.valid() ? -1 : area.symmetric ? area.width() : w;
    const QString dir = QString::fromStdWString(logFolder());
    QDir().mkpath(dir);
    const QString base = QStringLiteral("%1/snapshot-output%2-input%3-%4")
                             .arg(dir)
                             .arg(output)
                             .arg(input + 1)
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    QJsonObject info{{QStringLiteral("output"), output},
                     {QStringLiteral("input"), input + 1},
                     {QStringLiteral("device"), device},
                     {QStringLiteral("mode"), QString::fromLatin1(b->modeName, int(strnlen(b->modeName, sizeof(b->modeName))))},
                     {QStringLiteral("width"), w},
                     {QStringLiteral("height"), h},
                     {QStringLiteral("rowBytes"), int(s.rowBytes)},
                     {QStringLiteral("pixelFormat"), pixelFormatText(s.format)},
                     {QStringLiteral("activeLeft"), area.left},
                     {QStringLiteral("activeRight"), area.right},
                     {QStringLiteral("activeWidth"), area.width()},
                     {QStringLiteral("barsSymmetric"), area.symmetric},
                     {QStringLiteral("portraitDetected"), looksPortrait(active, w, h)},
                     {QStringLiteral("scaling"), int(m_configs[size_t(o)].scaling)}};
    if (!img.save(base + QStringLiteral(".png")))
        return {};
    info.insert(QStringLiteral("file"), QDir::toNativeSeparators(base + QStringLiteral(".png")));
    QFile jf(base + QStringLiteral(".json"));
    if (jf.open(QIODevice::WriteOnly))
        jf.write(QJsonDocument(info).toJson());
    return info;
}

// ------------------------------------------------------------------ resources
bool MainWindow::windowShown() const { return isVisible() && !isMinimized(); }

void MainWindow::updateTimers()
{
    if (!m_statusTimer || !m_resourceTimer)
        return;
    const bool shown = windowShown();
    m_statusTimer->setInterval(shown ? 500 : 2000);
    if (shown) {
        m_resourceTimer->start(1000);
        updateStatus();
        updateResources();
    } else {
        m_monitor->suspend(); // GPU counters closed: nothing is queried while the window is hidden
        if (m_tray)
            m_resourceTimer->start(5000);
        else
            m_resourceTimer->stop();
    }
}

namespace {
QString megabytes(uint64_t bytes)
{
    if (bytes >= 10ull * 1024 * 1024 * 1024)
        return QStringLiteral("%1 GB").arg(double(bytes) / (1024.0 * 1024 * 1024), 0, 'f', 0);
    if (bytes >= 1024ull * 1024 * 1024)
        return QStringLiteral("%1 GB").arg(double(bytes) / (1024.0 * 1024 * 1024), 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024), 0, 'f', 0);
}
// green / orange / red by load
QString loadColour(double percent, double orange, double red)
{
    const char* c = percent >= red ? "#e06060" : percent >= orange ? "#e0a040" : "#5ac48a";
    return QString::fromLatin1(c);
}
QString percent(double v, double orange, double red)
{
    return QStringLiteral("<span style='color:%1'>%2 %</span>")
        .arg(loadColour(v, orange, red))
        .arg(v, 0, 'f', v < 10 ? 1 : 0);
}
QString usedOf(uint64_t used, uint64_t total)
{
    const double share = total ? 100.0 * double(used) / double(total) : 0;
    return QStringLiteral("<span style='color:%1'>%2</span> / %3")
        .arg(loadColour(share, 75, 90), megabytes(used), megabytes(total));
}
} // namespace

void MainWindow::updateResources()
{
    if (!m_monitor)
        return;
    const bool shown = windowShown();
    // Teams processes with an enabled virtual device, shared memory and the outputs' own GPU time
    std::vector<unsigned long> pids;
    uint64_t shared = 0;
    double renderGpu = 0;
    for (int i = 0; i < kOutputs; ++i) {
        if (!m_engines[size_t(i)])
            continue;
        const OutputStatus st = m_engines[size_t(i)]->status();
        for (const InputStatus& in : st.inputs)
            if (in.writerPid)
                pids.push_back(in.writerPid);
        shared += uint64_t(std::max<long long>(0, st.sharedBytes));
        renderGpu += st.gpuMs * st.fps / 10.0; // ms per frame * frames per second -> percent
    }
    ResourceSample s = shown ? m_monitor->sample(pids) : m_monitor->sampleLight(pids);
    s.sharedMemory = shared;
    s.renderGpu = std::min(100.0, renderGpu);

    m_trayResources = tr("Tool: CPU %1 % · RAM %2").arg(s.tool.cpu, 0, 'f', 1).arg(megabytes(s.tool.workingSet))
                      + QLatin1Char('\n')
                      + tr("Computer: CPU %1 % · RAM %2 of %3")
                            .arg(s.systemCpu, 0, 'f', 0)
                            .arg(megabytes(s.ramUsed), megabytes(s.ramTotal));
    if (!shown || !m_resources)
        return;

    const QString sep = QStringLiteral(" · ");
    // tool
    QString tool = tr("<b>Tool</b> CPU %1").arg(percent(s.tool.cpu, 10, 25)) + sep
                   + tr("RAM %1").arg(megabytes(s.tool.workingSet));
    if (s.sharedMemory)
        tool += sep + tr("shared %1").arg(megabytes(s.sharedMemory));
    if (s.gpuCounters && s.tool.gpu >= 0)
        tool += sep + tr("GPU %1").arg(percent(s.tool.gpu, 30, 60)) + sep + tr("VRAM %1").arg(megabytes(s.tool.gpuMemory));
    else if (s.renderGpu > 0)
        tool += sep + tr("GPU %1 (own measurement)").arg(percent(s.renderGpu, 30, 60));
    // Teams
    QString teams;
    if (s.teams.valid)
        teams = tr("<b>Teams</b> (%n process(es) with virtual devices) CPU %1", nullptr, s.teamsProcesses)
                    .arg(percent(s.teams.cpu, 25, 50))
                + sep + tr("RAM %1").arg(megabytes(s.teams.workingSet))
                + (s.gpuCounters && s.teams.gpu >= 0 ? sep + tr("GPU %1").arg(percent(s.teams.gpu, 30, 60)) : QString());
    else
        teams = tr("<b>Teams</b> not connected");
    // computer
    QString system = tr("<b>Computer</b> CPU %1").arg(percent(s.systemCpu, 60, 85)) + sep
                     + tr("RAM %1").arg(usedOf(s.ramUsed, s.ramTotal));
    if (s.gpuCounters) {
        system += sep + tr("GPU %1").arg(percent(s.systemGpu, 60, 85));
        if (s.gpuMemoryTotal)
            system += sep + tr("VRAM %1").arg(usedOf(s.gpuMemoryUsed, s.gpuMemoryTotal));
    }
    const QString text = tool + QStringLiteral(" &nbsp;|&nbsp; ") + teams + QStringLiteral("<br>") + system;
    if (m_resources->text() != text)
        m_resources->setText(text);
}

// ------------------------------------------------------------------ tray, settings, close
void MainWindow::updateTray()
{
    if (!m_app.keepInTray || !QSystemTrayIcon::isSystemTrayAvailable()) {
        if (m_tray) {
            m_tray->hide();
            m_tray->deleteLater();
            m_tray = nullptr;
        }
        delete m_trayMenu;
        m_trayMenu = nullptr;
        m_trayStartAll = m_trayPauseAll = nullptr;
        return;
    }
    if (!m_tray) {
        m_tray = new QSystemTrayIcon(windowIcon(), this);
        connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
            if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick)
                showFromTray();
        });
    }
    delete m_trayMenu;
    m_trayMenu = new QMenu(this);
    m_trayMenu->addAction(tr("Show"), this, &MainWindow::showFromTray);
    m_trayMenu->addSeparator();
    m_trayStartAll = m_trayMenu->addAction(tr("Start all outputs"), this, [this] { setAllRunning(true); });
    m_trayPauseAll = m_trayMenu->addAction(tr("Pause all outputs"), this, [this] { setAllRunning(false); });
    m_trayMenu->addSeparator();
    m_trayMenu->addAction(tr("Quit"), this, &MainWindow::quitApp);
    m_tray->setContextMenu(m_trayMenu);
    m_tray->setToolTip(QStringLiteral("Teams-to-HDMIOutput-Tool"));
    m_tray->show();
}

void MainWindow::showFromTray()
{
    show();
    setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    raise();
    activateWindow();
}

void MainWindow::quitApp()
{
    m_quitting = true;
    saveSettings();
    qApp->quit();
}

void MainWindow::closeEvent(QCloseEvent* e)
{
    if (!m_quitting && m_app.keepInTray && m_tray) {
        hide();
        e->ignore();
        return;
    }
    saveSettings();
    e->accept();
    qApp->quit();
}

void MainWindow::showEvent(QShowEvent* e)
{
    QMainWindow::showEvent(e);
    updateTimers();
}

void MainWindow::hideEvent(QHideEvent* e)
{
    QMainWindow::hideEvent(e);
    updateTimers();
}

void MainWindow::changeEvent(QEvent* e)
{
    if (e->type() == QEvent::WindowStateChange)
        QTimer::singleShot(0, this, &MainWindow::updateTimers);
    if (e->type() == QEvent::LanguageChange) {
        buildMenus();
        for (int i = 0; i < kOutputs; ++i)
            m_configs[size_t(i)] = configFromPanel(i);
        buildUi();
        applyOutputs();
        updateTray();
    }
    QMainWindow::changeEvent(e);
}

void MainWindow::openSettings()
{
    SettingsDialog dlg(m_app, currentLanguageSetting(), this);
    connect(&dlg, &SettingsDialog::checkForUpdatesRequested, this, [this] { m_updater->check(false); });
    connect(&dlg, &SettingsDialog::supportRequested, m_updater, &Updater::openDonatePage);
    if (dlg.exec() != QDialog::Accepted)
        return;
    const AppSettings old = m_app;
    m_app = dlg.appSettings();
    if (m_app.runOnStartup != old.runOnStartup
        && !setAutostart(m_app.runOnStartup, QDir::toNativeSeparators(QApplication::applicationFilePath()).toStdWString()))
        QMessageBox::warning(this, tr("Settings"), tr("The autostart entry could not be changed."));
    m_app.runOnStartup = autostartEnabled();
    const QString lang = dlg.language();
    if (lang != currentLanguageSetting()) {
        QSettings().setValue(QStringLiteral("language"), lang);
        applyLanguage(lang); // -> LanguageChange -> UI rebuilt
    }
    updateTray();
    applyOutputs();
    if (m_app.apiEnabled != old.apiEnabled || m_app.apiPort != old.apiPort || m_app.apiNetwork != old.apiNetwork
        || m_app.apiToken != old.apiToken || (m_app.apiEnabled && m_api && !m_api->isListening()))
        startApi();
}

void MainWindow::startupTasks(bool checkUpdates, bool minimized)
{
    if (minimized) {
        if (m_app.keepInTray && m_tray)
            hide();
        else
            showMinimized();
    }
    if (checkUpdates && m_app.checkUpdatesOnStart)
        QTimer::singleShot(3000, this, [this] { m_updater->check(true); });
    if (registrationInfo().state == Registration::OtherDriver && !minimized)
        QTimer::singleShot(500, this, [this] {
            if (QMessageBox::question(this, QStringLiteral("Teams-to-HDMIOutput-Tool"),
                                      tr("Blackmagic Desktop Video has registered itself again (for example after an "
                                         "update), so Teams does not see the virtual HDMI outputs at the moment.\n\n"
                                         "Re-activate the virtual device now? The Blackmagic devices stay available."))
                == QMessageBox::Yes) {
                if (!reactivateDevice())
                    QMessageBox::warning(this, QStringLiteral("Teams-to-HDMIOutput-Tool"),
                                         tr("The virtual device could not be registered. Please run the installer "
                                            "again."));
                updateRegistrationBanner();
            }
        });
}

} // namespace thdmi
