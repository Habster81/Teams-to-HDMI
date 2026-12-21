// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "UpdateDialog.h"

#include <QApplication>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QLabel>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace thdmi {

UpdateDialog::UpdateDialog(Updater* updater, const UpdateInfo& info, const QString& lang, QWidget* parent)
    : QDialog(parent), m_updater(updater), m_info(info)
{
    setWindowTitle(tr("Update available"));
    setMinimumWidth(520);
    auto* head = new QLabel(tr("<h3>Teams-to-HDMIOutput-Tool %1 is available</h3><p>Installed version: %2%3</p>")
                                .arg(info.version.toString(), Updater::currentVersion().toString(),
                                     info.date.isEmpty() ? QString() : tr("<br>Released: %1").arg(info.date)));
    auto* notes = new QTextBrowser;
    notes->setPlainText(info.notes(lang).isEmpty() ? tr("No release notes.") : info.notes(lang));
    notes->setMinimumHeight(180);
    m_status = new QLabel;
    m_progress = new QProgressBar;
    m_progress->setVisible(false);
    m_install = new QPushButton(tr("Download and install"));
    m_install->setDefault(true);
    m_archive = new QPushButton(tr("Version archive"));
    m_later = new QPushButton(tr("Later"));

    auto* buttons = new QHBoxLayout;
    buttons->addWidget(m_archive);
    buttons->addStretch(1);
    buttons->addWidget(m_later);
    buttons->addWidget(m_install);
    auto* lay = new QVBoxLayout(this);
    lay->addWidget(head);
    lay->addWidget(new QLabel(tr("What's new:")));
    lay->addWidget(notes, 1);
    lay->addWidget(m_progress);
    lay->addWidget(m_status);
    lay->addLayout(buttons);

    connect(m_archive, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(web::kArchive); });
    connect(m_later, &QPushButton::clicked, this, [this] {
        m_updater->cancelDownload();
        reject();
    });
    connect(m_install, &QPushButton::clicked, this, &UpdateDialog::startDownload);
    connect(m_updater, &Updater::downloadProgress, this, [this](qint64 rec, qint64 total) {
        m_progress->setMaximum(total > 0 ? int(total / 1024) : 0);
        m_progress->setValue(int(rec / 1024));
    });
    connect(m_updater, &Updater::downloadFailed, this, [this](const QString& err) {
        m_status->setText(tr("Download failed: %1").arg(err));
        m_install->setEnabled(true);
        m_progress->setVisible(false);
    });
    connect(m_updater, &Updater::downloadFinished, this, [this](const QString& file) {
        m_status->setText(tr("Starting the installer..."));
        if (QProcess::startDetached(file, {})) {
            accept();
            qApp->exit(0); // the installer replaces the running program
        } else {
            m_status->setText(tr("Could not start the installer: %1").arg(file));
            m_install->setEnabled(true);
        }
    });
}

void UpdateDialog::startDownload()
{
    m_install->setEnabled(false);
    m_progress->setVisible(true);
    m_progress->setRange(0, 0);
    m_status->setText(tr("Downloading %1...").arg(m_info.file));
    m_updater->download(m_info);
}

} // namespace thdmi
