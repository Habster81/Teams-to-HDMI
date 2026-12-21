// Teams-to-HDMIOutput-Tool - remote control: a small HTTP/1.1 server with a JSON API (for Bitfocus Companion etc.)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
//
// Endpoints (JSON, outputs/inputs/presets numbered from 1):
//   GET    /api/state
//   POST   /api/outputs/{id}/program        {"input": k}
//   GET    /api/outputs/{id}/program/{k}    (also POST; for simple HTTP buttons)
//   POST   /api/outputs/{id}/start | /pause (also GET)
//   POST   /api/start-all | /api/pause-all  (also GET)
//   POST   /api/outputs/{id}/transition     {"type": "cut"|"mix", "durationMs": 500}
//   GET    /api/presets
//   POST   /api/presets                     {"name": "..."}  saves the program routing of all outputs
//   POST   /api/presets/{id}/recall         (also GET)
//   DELETE /api/presets/{id}
// Token (optional): header X-Api-Token or ?token=...
#include "ApiServer.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonDocument>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QUrlQuery>

namespace thdmi {

namespace {
constexpr int kMaxRequestBytes = 64 * 1024;

QByteArray reasonPhrase(int status)
{
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    default: return "Error";
    }
}

ApiResponse error(int status, const QString& text)
{
    ApiResponse r;
    r.status = status;
    r.body = QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), text}};
    return r;
}

ApiResponse ok(QJsonObject body = {})
{
    body.insert(QStringLiteral("ok"), true);
    return ApiResponse{200, body};
}

// strictly positive number, else 0
int toId(const QString& s)
{
    bool good = false;
    const int v = s.toInt(&good);
    return good && v > 0 ? v : 0;
}

// constant time, so the token cannot be guessed character by character
bool sameToken(const QByteArray& a, const QByteArray& b)
{
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (int i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}
} // namespace

ApiServer::ApiServer(ApiController* controller, QObject* parent) : QObject(parent), m_controller(controller) {}

ApiServer::~ApiServer() { stop(); }

bool ApiServer::start(quint16 port, bool network, const QString& token)
{
    stop();
    m_token = token;
    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, &ApiServer::onConnection);
    if (!m_server->listen(network ? QHostAddress::Any : QHostAddress::LocalHost, port)) {
        m_error = m_server->errorString();
        delete m_server;
        m_server = nullptr;
        return false;
    }
    m_error.clear();
    return true;
}

void ApiServer::stop()
{
    if (!m_server)
        return;
    m_server->close();
    m_buffers.clear();
    // the connections are children of the server and go with it; no more signals to this object
    for (QTcpSocket* s : m_server->findChildren<QTcpSocket*>()) {
        s->disconnect(this);
        s->abort();
    }
    delete m_server;
    m_server = nullptr;
}

bool ApiServer::isListening() const { return m_server && m_server->isListening(); }

quint16 ApiServer::port() const { return m_server ? m_server->serverPort() : 0; }

void ApiServer::onConnection()
{
    while (QTcpSocket* s = m_server->nextPendingConnection()) {
        m_buffers.insert(s, QByteArray());
        connect(s, &QTcpSocket::readyRead, this, [this, s] { onReadyRead(s); });
        connect(s, &QTcpSocket::disconnected, this, [this, s] {
            m_buffers.remove(s);
            s->deleteLater();
        });
    }
}

void ApiServer::onReadyRead(QTcpSocket* s)
{
    auto it = m_buffers.find(s);
    if (it == m_buffers.end())
        return;
    QByteArray& buf = it.value();
    buf += s->readAll();
    if (buf.size() > kMaxRequestBytes) {
        reply(s, error(413, QStringLiteral("request too large")));
        return;
    }
    const int headerEnd = buf.indexOf("\r\n\r\n");
    if (headerEnd < 0)
        return; // wait for the rest of the header
    const QList<QByteArray> lines = buf.left(headerEnd).split('\n');
    const QList<QByteArray> requestLine = lines.value(0).trimmed().split(' ');
    if (requestLine.size() < 2) {
        reply(s, error(400, QStringLiteral("bad request line")));
        return;
    }
    QHash<QByteArray, QByteArray> headers;
    for (int i = 1; i < lines.size(); ++i) {
        const int colon = lines[i].indexOf(':');
        if (colon > 0)
            headers.insert(lines[i].left(colon).trimmed().toLower(), lines[i].mid(colon + 1).trimmed());
    }
    const int length = headers.value("content-length", "0").toInt();
    if (length < 0 || length > kMaxRequestBytes) {
        reply(s, error(413, QStringLiteral("request too large")));
        return;
    }
    if (buf.size() < headerEnd + 4 + length)
        return; // wait for the body
    const QByteArray body = buf.mid(headerEnd + 4, length);
    const QByteArray method = requestLine[0].toUpper();
    const QUrl url(QString::fromUtf8(requestLine[1]));

    if (!m_token.isEmpty()) {
        QByteArray given = headers.value("x-api-token");
        if (given.isEmpty())
            given = QUrlQuery(url).queryItemValue(QStringLiteral("token"), QUrl::FullyDecoded).toUtf8();
        if (!sameToken(given, m_token.toUtf8())) {
            reply(s, error(401, QStringLiteral("missing or wrong API token")));
            return;
        }
    }
    QJsonObject json;
    if (!body.trimmed().isEmpty()) {
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            reply(s, error(400, QStringLiteral("body is not a JSON object")));
            return;
        }
        json = doc.object();
    }
    reply(s, handle(method, url.path(), json));
}

void ApiServer::reply(QTcpSocket* s, const ApiResponse& r)
{
    const QByteArray body = QJsonDocument(r.body).toJson(QJsonDocument::Compact);
    QByteArray out = "HTTP/1.1 " + QByteArray::number(r.status) + ' ' + reasonPhrase(r.status) + "\r\n";
    out += "Content-Type: application/json; charset=utf-8\r\n";
    out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    out += "Cache-Control: no-store\r\n";
    out += "Connection: close\r\n\r\n";
    out += body;
    m_buffers.remove(s);
    s->write(out);
    s->disconnectFromHost();
}

ApiResponse ApiServer::handle(const QByteArray& method, const QString& path, const QJsonObject& body)
{
    QStringList p = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (p.isEmpty() || p[0] != QLatin1String("api"))
        return error(404, QStringLiteral("unknown path; the API is below /api"));
    p.removeFirst();
    const bool get = method == "GET", post = method == "POST", del = method == "DELETE";
    const bool action = get || post; // actions also work with GET, for simple HTTP buttons

    if (p.isEmpty()) {
        if (!get)
            return error(405, QStringLiteral("use GET"));
        return ok({{QStringLiteral("name"), QStringLiteral("Teams-to-HDMIOutput-Tool")},
                   {QStringLiteral("version"), QCoreApplication::applicationVersion()}});
    }
    if (p.size() == 1 && p[0] == QLatin1String("state")) {
        if (!get)
            return error(405, QStringLiteral("use GET"));
        return ok(m_controller->apiState());
    }
    if (p.size() == 1 && (p[0] == QLatin1String("start-all") || p[0] == QLatin1String("pause-all"))) {
        if (!action)
            return error(405, QStringLiteral("use POST"));
        m_controller->apiSetAllRunning(p[0] == QLatin1String("start-all"));
        return ok();
    }
    if (p[0] == QLatin1String("outputs") && p.size() >= 3) {
        const int out = toId(p[1]);
        if (!out)
            return error(404, QStringLiteral("unknown output"));
        const QString& what = p[2];
        if (what == QLatin1String("program") && (p.size() == 3 || p.size() == 4)) {
            if (!action)
                return error(405, QStringLiteral("use POST"));
            const QJsonValue iv = p.size() == 4 ? QJsonValue(p[3]) : body.value(QStringLiteral("input"));
            int input = iv.isDouble() ? iv.toInt() : iv.isString() ? toId(iv.toString()) : 0;
            if (iv.isString() && iv.toString().compare(QLatin1String("activespeaker"), Qt::CaseInsensitive) == 0) {
                input = m_controller->apiActiveSpeaker(out).value(QStringLiteral("input")).toInt();
                if (input <= 0)
                    return error(404, QStringLiteral("unknown output or Active Speaker input not added"));
            }
            if (input <= 0)
                return error(400, QStringLiteral("input missing"));
            if (!m_controller->apiSetProgram(out, input))
                return error(404, QStringLiteral("unknown output or input"));
            return ok();
        }
        if ((what == QLatin1String("start") || what == QLatin1String("pause")) && p.size() == 3) {
            if (!action)
                return error(405, QStringLiteral("use POST"));
            if (!m_controller->apiSetRunning(out, what == QLatin1String("start")))
                return error(404, QStringLiteral("unknown output or no monitor chosen"));
            return ok();
        }
        if (what == QLatin1String("audio") && (p.size() == 3 || p.size() == 4)) {
            if (!action)
                return error(405, QStringLiteral("use POST"));
            // {"source": "auto"} or {"source": 2}, or /audio/auto, /audio/2
            const QJsonValue v = p.size() == 4 ? QJsonValue(p[3]) : body.value(QStringLiteral("source"));
            int input = -1;
            if (v.isString() && v.toString().compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0)
                input = 0;
            else if (v.isDouble())
                input = v.toInt() > 0 ? v.toInt() : -1;
            else if (v.isString())
                input = toId(v.toString()) > 0 ? toId(v.toString()) : -1;
            if (input < 0)
                return error(400, QStringLiteral("source must be auto or an input number"));
            if (!m_controller->apiSetAudioSource(out, input))
                return error(404, QStringLiteral("unknown output or input"));
            return ok();
        }
        if (what == QLatin1String("activespeaker") && p.size() == 3) {
            // GET: settings; POST {"enabled": true, "source": "" (automatic) or a name, "delayMs": 80}
            if (get)
                return m_controller->apiActiveSpeaker(out).isEmpty()
                           ? error(404, QStringLiteral("unknown output"))
                           : ok({{QStringLiteral("activeSpeaker"), m_controller->apiActiveSpeaker(out)}});
            if (!post)
                return error(405, QStringLiteral("use GET or POST"));
            const QJsonValue en = body.value(QStringLiteral("enabled"));
            const QJsonValue src = body.value(QStringLiteral("source"));
            const QJsonValue d = body.value(QStringLiteral("delayMs"));
            if ((!en.isUndefined() && !en.isBool()) || (!src.isUndefined() && !src.isString() && !src.isNull()))
                return error(400, QStringLiteral("enabled must be true/false, source a name or empty"));
            if (!d.isUndefined() && (!d.isDouble() || d.toInt() < 0 || d.toInt() > 500))
                return error(400, QStringLiteral("delayMs must be 0..500"));
            if (m_controller->apiSetActiveSpeaker(out, en, src.isNull() ? QJsonValue(QString()) : src, d.isDouble() ? d.toInt() : -1))
                return error(404, QStringLiteral("unknown output"));
            return ok({{QStringLiteral("activeSpeaker"), m_controller->apiActiveSpeaker(out)}});
        }
        if (what == QLatin1String("snapshot") && p.size() == 3) {
            if (!action)
                return error(405, QStringLiteral("use POST"));
            const QJsonObject snap = m_controller->apiSnapshot(out);
            if (snap.isEmpty())
                return error(404, QStringLiteral("unknown output or no picture from Teams"));
            return ok({{QStringLiteral("snapshot"), snap}});
        }
        if (what == QLatin1String("transition") && p.size() == 3) {
            if (!post)
                return error(405, QStringLiteral("use POST"));
            const QString type = body.value(QStringLiteral("type")).toString(QStringLiteral("cut")).toLower();
            if (type != QLatin1String("cut") && type != QLatin1String("mix"))
                return error(400, QStringLiteral("type must be cut or mix"));
            const int ms = body.value(QStringLiteral("durationMs")).toInt(-1);
            if (!m_controller->apiSetTransition(out, type == QLatin1String("mix"), ms))
                return error(404, QStringLiteral("unknown output"));
            return ok();
        }
        return error(404, QStringLiteral("unknown path"));
    }
    if (p.size() == 2 && p[0] == QLatin1String("ndi") && p[1] == QLatin1String("sources")) {
        if (!get)
            return error(405, QStringLiteral("use GET"));
        return ok(m_controller->apiNdiSources());
    }
    if (p[0] == QLatin1String("presets")) {
        if (p.size() == 1) {
            if (get)
                return ok({{QStringLiteral("presets"), m_controller->apiPresets()}});
            if (post) {
                const QString name = body.value(QStringLiteral("name")).toString().trimmed();
                return ok({{QStringLiteral("preset"), m_controller->apiSavePreset(name)}});
            }
            return error(405, QStringLiteral("use GET or POST"));
        }
        const int id = toId(p[1]);
        if (!id)
            return error(404, QStringLiteral("unknown preset"));
        if (p.size() == 2) {
            if (!del)
                return error(405, QStringLiteral("use DELETE"));
            return m_controller->apiDeletePreset(id) ? ok() : error(404, QStringLiteral("unknown preset"));
        }
        if (p.size() == 3 && p[2] == QLatin1String("recall")) {
            if (!action)
                return error(405, QStringLiteral("use POST"));
            return m_controller->apiRecallPreset(id) ? ok() : error(404, QStringLiteral("unknown preset"));
        }
    }
    return error(404, QStringLiteral("unknown path"));
}

} // namespace thdmi
