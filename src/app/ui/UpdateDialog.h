// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include "Updater.h"

#include <QDialog>

class QLabel;
class QTextBrowser;
class QProgressBar;
class QPushButton;

namespace thdmi {

// "New version available" with direct download and install.
class UpdateDialog : public QDialog {
    Q_OBJECT
public:
    UpdateDialog(Updater* updater, const UpdateInfo& info, const QString& lang, QWidget* parent = nullptr);

private:
    void startDownload();

    Updater* m_updater;
    UpdateInfo m_info;
    QLabel* m_status;
    QProgressBar* m_progress;
    QPushButton* m_install;
    QPushButton* m_archive;
    QPushButton* m_later;
};

} // namespace thdmi
