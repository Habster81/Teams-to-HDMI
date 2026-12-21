// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "SettingsDialog.h"

#include "Updater.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QGuiApplication>
#include <QHostInfo>
#include <QLineEdit>
#include <QRandomGenerator>
#include <QSpinBox>
#include <QUrl>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>

namespace thdmi {

SettingsDialog::SettingsDialog(const AppSettings& app, const QString& language, QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Settings"));
    setMinimumWidth(580);

    m_lang = new QComboBox;
    m_lang->addItem(tr("System default"), QString());
    m_lang->addItem(QStringLiteral("Deutsch"), QStringLiteral("de"));
    m_lang->addItem(QStringLiteral("English"), QStringLiteral("en"));
    m_lang->setCurrentIndex(std::max(0, m_lang->findData(language)));
    m_runOnStartup = new QCheckBox(tr("Run on startup"));
    m_runOnStartup->setChecked(app.runOnStartup);
    m_runOnStartup->setToolTip(tr("Starts the program minimised when you sign in to Windows."));
    m_keepInTray = new QCheckBox(tr("Keep running in the system tray when closing"));
    m_keepInTray->setChecked(app.keepInTray);
    m_keepInTray->setToolTip(tr("Closing the window keeps the outputs running. Quit from the tray icon."));
    m_deviceLog = new QCheckBox(tr("Write a diagnostic log of the virtual device"));
    m_deviceLog->setChecked(app.deviceLog);
    m_deviceLog->setToolTip(tr("Records how Teams uses the virtual device. Takes effect when Teams is restarted."));
    auto* general = new QGroupBox(tr("General"));
    auto* gForm = new QFormLayout(general);
    gForm->addRow(tr("Language"), m_lang);
    gForm->addRow(m_runOnStartup);
    gForm->addRow(m_keepInTray);
    gForm->addRow(m_deviceLog);

    m_processing = new QComboBox;
    m_processing->addItem(tr("Automatic (recommended)"));
    m_processing->addItem(tr("Prefer GPU"));
    m_processing->addItem(tr("Prefer CPU"));
    m_processing->setCurrentIndex(std::clamp(app.processing, 0, 2));
    auto* processingHint = new QLabel(
        tr("Where the video is converted for the monitor. Automatic uses the graphics card and moves the work to "
           "the processor only when the graphics card is clearly overloaded; under load it also raises the "
           "priority of the outputs."));
    processingHint->setWordWrap(true);
    processingHint->setObjectName(QStringLiteral("hint"));
    auto* processing = new QGroupBox(tr("Processing"));
    auto* pForm = new QFormLayout(processing);
    pForm->addRow(tr("Video conversion"), m_processing);
    pForm->addRow(processingHint);

    m_apiEnabled = new QCheckBox(tr("Allow remote control (REST API, e.g. Bitfocus Companion)"));
    m_apiEnabled->setChecked(app.apiEnabled);
    m_apiPort = new QSpinBox;
    m_apiPort->setRange(1024, 65535);
    m_apiPort->setValue(std::clamp(app.apiPort, 1024, 65535));
    m_apiNetwork = new QCheckBox(tr("Allow access from other computers in the network"));
    m_apiNetwork->setChecked(app.apiNetwork);
    m_apiNetwork->setToolTip(tr("Off: only programs on this computer can connect (127.0.0.1). Windows may ask "
                                "for a firewall permission when this is switched on."));
    m_apiToken = new QLineEdit(app.apiToken);
    m_apiToken->setPlaceholderText(tr("(no token)"));
    m_apiToken->setToolTip(tr("When set, every request must send it as header X-Api-Token or as ?token=..."));
    auto* newToken = new QPushButton(tr("Generate"));
    auto* tokenRow = new QHBoxLayout;
    tokenRow->addWidget(m_apiToken, 1);
    tokenRow->addWidget(newToken);
    auto* copyUrl = new QPushButton(tr("Copy example URL"));
    copyUrl->setToolTip(tr("Copies a URL that switches output 1 to Teams input 2, e.g. for a Generic HTTP button."));
    auto* apiHint = new QLabel(tr("Switch Teams inputs, start/pause outputs and recall presets from Bitfocus "
                                  "Companion (module \"Teams HDMI Out\" or \"Generic HTTP\") or any "
                                  "HTTP client. See the manual for all commands."));
    apiHint->setWordWrap(true);
    apiHint->setObjectName(QStringLiteral("hint"));
    auto* api = new QGroupBox(tr("Remote control (REST API)"));
    auto* aForm = new QFormLayout(api);
    aForm->addRow(m_apiEnabled);
    aForm->addRow(tr("Port"), m_apiPort);
    aForm->addRow(m_apiNetwork);
    aForm->addRow(tr("API token"), tokenRow);
    aForm->addRow(QString(), copyUrl);
    aForm->addRow(apiHint);
    const auto updateApi = [this, copyUrl, newToken] {
        const bool on = m_apiEnabled->isChecked();
        m_apiPort->setEnabled(on);
        m_apiNetwork->setEnabled(on);
        m_apiToken->setEnabled(on);
        newToken->setEnabled(on);
        copyUrl->setEnabled(on);
    };
    updateApi();
    connect(m_apiEnabled, &QCheckBox::toggled, this, updateApi);
    connect(newToken, &QPushButton::clicked, this, [this] {
        QString t;
        const QString chars = QStringLiteral("abcdefghijkmnpqrstuvwxyzABCDEFGHJKLMNPQRSTUVWXYZ23456789");
        for (int i = 0; i < 24; ++i)
            t += chars.at(int(QRandomGenerator::system()->bounded(chars.size())));
        m_apiToken->setText(t);
    });
    connect(copyUrl, &QPushButton::clicked, this, [this] {
        QString url = QStringLiteral("http://%1:%2/api/outputs/1/program/2")
                          .arg(m_apiNetwork->isChecked() ? QHostInfo::localHostName() : QStringLiteral("127.0.0.1"))
                          .arg(m_apiPort->value());
        if (!m_apiToken->text().trimmed().isEmpty())
            url += QStringLiteral("?token=") + QString::fromUtf8(QUrl::toPercentEncoding(m_apiToken->text().trimmed()));
        QGuiApplication::clipboard()->setText(url);
    });

    m_checkOnStart = new QCheckBox(tr("Check for updates when the program starts"));
    m_checkOnStart->setChecked(app.checkUpdatesOnStart);
    auto* checkNow = new QPushButton(tr("Check for update"));
    auto* archive = new QPushButton(tr("Version archive"));
    auto* version = new QLabel(tr("Installed version: %1").arg(Updater::currentVersion().toString()));
    auto* supportText = new QLabel(
        tr("If you find my projects useful, you can support their further development financially and "
           "help keep these scripts and tools freely available to everyone.\n"
           "Any support is voluntary and greatly appreciated."));
    supportText->setWordWrap(true);
    supportText->setMinimumHeight(supportText->fontMetrics().lineSpacing() * 4 + 4);
    auto* support = new QPushButton(tr("Support my projects"));
    auto* updates = new QGroupBox(tr("Updates"));
    auto* uLay = new QVBoxLayout(updates);
    uLay->addWidget(version);
    uLay->addWidget(m_checkOnStart);
    auto* uButtons = new QHBoxLayout;
    uButtons->addWidget(checkNow);
    uButtons->addWidget(archive);
    uButtons->addStretch(1);
    uLay->addLayout(uButtons);
    uLay->addSpacing(8);
    uLay->addWidget(supportText);
    auto* sButtons = new QHBoxLayout;
    sButtons->addWidget(support);
    sButtons->addStretch(1);
    uLay->addLayout(sButtons);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* lay = new QVBoxLayout(this);
    lay->addWidget(general);
    lay->addWidget(processing);
    lay->addWidget(api);
    lay->addWidget(updates);
    lay->addWidget(buttons);

    connect(checkNow, &QPushButton::clicked, this, &SettingsDialog::checkForUpdatesRequested);
    connect(archive, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(web::kArchive); });
    connect(support, &QPushButton::clicked, this, &SettingsDialog::supportRequested);
}

AppSettings SettingsDialog::appSettings() const
{
    AppSettings a;
    a.checkUpdatesOnStart = m_checkOnStart->isChecked();
    a.runOnStartup = m_runOnStartup->isChecked();
    a.keepInTray = m_keepInTray->isChecked();
    a.deviceLog = m_deviceLog->isChecked();
    a.processing = m_processing->currentIndex();
    a.apiEnabled = m_apiEnabled->isChecked();
    a.apiPort = m_apiPort->value();
    a.apiNetwork = m_apiNetwork->isChecked();
    a.apiToken = m_apiToken->text().trimmed();
    return a;
}

QString SettingsDialog::language() const { return m_lang->currentData().toString(); }

} // namespace thdmi
