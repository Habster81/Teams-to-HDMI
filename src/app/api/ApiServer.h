// Teams-to-HDMIOutput-Tool - remote control: a small HTTP/1.1 server with a JSON API (for Bitfocus Companion etc.)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

class QTcpServer;
class QTcpSocket;

namespace thdmi {

// What the API can do. Outputs, inputs and presets are numbered from 1.
class ApiController {
public:
    virtual ~ApiController() = default;
    virtual QJsonObject apiState() = 0;
    virtual bool apiSetProgram(int output, int input) = 0;
    virtual bool apiSetRunning(int output, bool running) = 0;
    virtual void apiSetAllRunning(bool running) = 0;
    virtual bool apiSetTransition(int output, bool mix, int durationMs) = 0;
    virtual QJsonArray apiPresets() = 0;
    virtual QJsonObject apiSavePreset(const QString& name) = 0;
    virtual bool apiRecallPreset(int id) = 0;
    virtual bool apiDeletePreset(int id) = 0;
    // diagnostics: saves the current program picture of an output (PNG + JSON in the log folder); empty = none
    virtual QJsonObject apiSnapshot(int output) = 0;
    // sound source of an output: input from 1, 0 = automatic (first input with sound)
    virtual bool apiSetAudioSource(int output, int input) = 0;
    // NDI: {runtime, runtimeUrl, toolsUrl, sources[]}
    virtual QJsonObject apiNdiSources() = 0;
    // input "Active Speaker (NDI)": {enabled, source ("" = automatic), delayMs, input (id, 0 = off)}; empty = unknown output
    virtual QJsonObject apiActiveSpeaker(int output) = 0;
    // enabled/source undefined = unchanged, delayMs < 0 = unchanged. 0 = done, 404 unknown output
    virtual int apiSetActiveSpeaker(int output, const QJsonValue& enabled, const QJsonValue& source, int delayMs) = 0;
};

struct ApiResponse {
    int status = 200;
    QJsonObject body;
};

class ApiServer : public QObject {
    Q_OBJECT
public:
    explicit ApiServer(ApiController* controller, QObject* parent = nullptr);
    ~ApiServer() override;

    // network = false: only this computer (127.0.0.1); token empty: no token needed
    bool start(quint16 port, bool network, const QString& token);
    void stop();
    bool isListening() const;
    quint16 port() const;
    QString errorString() const { return m_error; }

    // routing without sockets (also used by the tests)
    ApiResponse handle(const QByteArray& method, const QString& path, const QJsonObject& body);

private:
    void onConnection();
    void onReadyRead(QTcpSocket* s);
    void reply(QTcpSocket* s, const ApiResponse& r);

    ApiController* m_controller;
    QTcpServer* m_server = nullptr;
    QString m_token;
    QString m_error;
    QHash<QTcpSocket*, QByteArray> m_buffers;
};

} // namespace thdmi
