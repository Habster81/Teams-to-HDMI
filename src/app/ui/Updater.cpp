// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "Updater.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>

#ifndef THDMI_VERSION
#define THDMI_VERSION "0.0.0"
#endif

namespace thdmi {

namespace {
QNetworkRequest request(const QUrl& url)
{
    QNetworkRequest r(url);
    r.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    r.setHeader(QNetworkRequest::UserAgentHeader,
                QStringLiteral("Teams-to-HDMIOutput-Tool/%1").arg(QStringLiteral(THDMI_VERSION)));
    r.setTransferTimeout(15000);
    return r;
}
} // namespace

Updater::Updater(QObject* parent) : QObject(parent), m_net(new QNetworkAccessManager(this))
{
    qRegisterMetaType<thdmi::UpdateInfo>();
}

QVersionNumber Updater::currentVersion() { return QVersionNumber::fromString(QStringLiteral(THDMI_VERSION)); }

bool Updater::parseLatest(const QByteArray& json, UpdateInfo* out, QString* error)
{
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QCoreApplication::translate("thdmi", "Invalid version information (%1)").arg(pe.errorString());
        return false;
    }
    const QJsonObject o = doc.object();
    UpdateInfo i;
    i.version = QVersionNumber::fromString(o.value(QStringLiteral("version")).toString());
    i.date = o.value(QStringLiteral("date")).toString();
    i.file = o.value(QStringLiteral("file")).toString();
    i.url = QUrl(o.value(QStringLiteral("url")).toString());
    i.size = qint64(o.value(QStringLiteral("size")).toDouble());
    i.sha256 = o.value(QStringLiteral("sha256")).toString().toLower();
    const QJsonObject notes = o.value(QStringLiteral("notes")).toObject();
    i.notesDe = notes.value(QStringLiteral("de")).toString();
    i.notesEn = notes.value(QStringLiteral("en")).toString();
    if (i.version.isNull() || !i.url.isValid() || i.url.scheme() != QLatin1String("https")) {
        if (error)
            *error = QCoreApplication::translate("thdmi", "Invalid version information");
        return false;
    }
    if (i.file.isEmpty())
        i.file = QFileInfo(i.url.path()).fileName();
    *out = i;
    return true;
}

void Updater::check(bool silent)
{
    QNetworkReply* reply = m_net->get(request(web::kLatest));
    connect(reply, &QNetworkReply::finished, this, [this, reply, silent] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            if (!silent)
                emit checkFailed(reply->errorString());
            return;
        }
        UpdateInfo info;
        QString err;
        if (!parseLatest(reply->readAll(), &info, &err)) {
            if (!silent)
                emit checkFailed(err);
            return;
        }
        if (info.version > currentVersion())
            emit updateAvailable(info);
        else if (!silent)
            emit upToDate(info.version);
    });
}

void Updater::download(const UpdateInfo& info)
{
    cancelDownload();
    QString name = QFileInfo(info.file).fileName(); // no path components from the server
    if (name.isEmpty() || !name.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive))
        name = QStringLiteral("Teams-to-HDMIOutput-Tool-%1.exe").arg(info.version.toString());
    const QString target = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(name);
    m_download = m_net->get(request(info.url));
    m_download->setProperty("target", target);
    connect(m_download, &QNetworkReply::downloadProgress, this, &Updater::downloadProgress);
    connect(m_download, &QNetworkReply::finished, this, [this, info, target] {
        QNetworkReply* reply = m_download;
        m_download = nullptr;
        if (!reply)
            return;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            emit downloadFailed(reply->errorString());
            return;
        }
        const QByteArray data = reply->readAll();
        if (!info.sha256.isEmpty()
            && QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() != info.sha256.toLatin1()) {
            emit downloadFailed(QCoreApplication::translate("thdmi", "Checksum of the download does not match."));
            return;
        }
        QFile f(target);
        if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size()) {
            emit downloadFailed(f.errorString());
            return;
        }
        f.close();
        emit downloadFinished(target);
    });
}

void Updater::cancelDownload()
{
    if (m_download) {
        QNetworkReply* r = m_download;
        m_download = nullptr;
        r->abort();
        r->deleteLater();
    }
}

void Updater::openDonatePage()
{
    // The donation link is kept in one text file on the web space.
    QNetworkReply* reply = m_net->get(request(web::kDonateUrlFile));
    connect(reply, &QNetworkReply::finished, this, [reply] {
        reply->deleteLater();
        const QUrl url(QString::fromUtf8(reply->readAll()).trimmed());
        if (reply->error() == QNetworkReply::NoError && url.isValid()
            && (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http")))
            QDesktopServices::openUrl(url);
        else
            QDesktopServices::openUrl(web::kArchive); // fallback: project page with support section
    });
}

} // namespace thdmi
