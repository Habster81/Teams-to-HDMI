// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <QObject>
#include <QString>
#include <QUrl>
#include <QVersionNumber>

class QNetworkAccessManager;
class QNetworkReply;

namespace thdmi {

// Web locations (one place to change)
namespace web {
inline const QUrl kArchive{QStringLiteral("https://www.habster.ch/Teams-to-HDMIOutput-Tool/")};
inline const QUrl kLatest{QStringLiteral("https://www.habster.ch/Teams-to-HDMIOutput-Tool/index.php?action=latest")};
inline const QUrl kDonateUrlFile{QStringLiteral("https://www.habster.ch/donate-url.txt")};
} // namespace web

struct UpdateInfo {
    QVersionNumber version;
    QString date;
    QString file;
    QUrl url;
    qint64 size = 0;
    QString sha256;
    QString notesDe, notesEn;
    QString notes(const QString& lang) const { return lang == QLatin1String("de") && !notesDe.isEmpty() ? notesDe : notesEn; }
};

// Checks latest.json on the web space and downloads the installer.
class Updater : public QObject {
    Q_OBJECT
public:
    explicit Updater(QObject* parent = nullptr);

    static QVersionNumber currentVersion();
    static bool parseLatest(const QByteArray& json, UpdateInfo* out, QString* error);

    // silent: only report when a newer version exists (used at program start)
    void check(bool silent);
    void download(const UpdateInfo& info);
    void cancelDownload();
    void openDonatePage();

signals:
    void updateAvailable(const thdmi::UpdateInfo& info);
    void upToDate(const QVersionNumber& latest);
    void checkFailed(const QString& error);
    void downloadProgress(qint64 received, qint64 total);
    void downloadFinished(const QString& file); // ready to run
    void downloadFailed(const QString& error);

private:
    QNetworkAccessManager* m_net;
    QNetworkReply* m_download = nullptr;
};

} // namespace thdmi

Q_DECLARE_METATYPE(thdmi::UpdateInfo)
