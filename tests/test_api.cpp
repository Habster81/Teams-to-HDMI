// Teams-to-HDMIOutput-Tool - tests the REST API: real HTTP requests against the server on a free port.
// No window, no GUI: QCoreApplication and a fake controller.
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "../src/app/api/ApiServer.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QTcpSocket>

#include <cstdio>
#include <vector>

using namespace thdmi;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::printf("FAILED line %d: %s\n", __LINE__, #cond);                                                      \
            ++g_failures;                                                                                              \
        }                                                                                                              \
    } while (0)

// two outputs: output 1 with 3 Teams inputs, output 2 with 1
class FakeController : public ApiController {
public:
    std::vector<int> program{1, 1};
    std::vector<int> inputs{3, 1};
    std::vector<bool> running{false, false};
    bool mix = false;
    int mixMs = 0;
    struct P {
        int id;
        QString name;
        std::vector<int> program;
    };
    std::vector<P> presets;
    int nextId = 1;

    QJsonObject apiState() override
    {
        QJsonArray outs;
        for (size_t i = 0; i < program.size(); ++i)
            outs.append(QJsonObject{{QStringLiteral("id"), int(i) + 1},
                                    {QStringLiteral("program"), program[i]},
                                    {QStringLiteral("running"), bool(running[i])}});
        return QJsonObject{{QStringLiteral("outputs"), outs}};
    }
    bool apiSetProgram(int o, int in) override
    {
        if (o < 1 || o > int(program.size()) || in < 1 || in > inputs[size_t(o - 1)] + (o == 1 && asOn ? 1 : 0))
            return false;
        program[size_t(o - 1)] = in;
        return true;
    }
    bool apiSetRunning(int o, bool r) override
    {
        if (o < 1 || o > int(running.size()))
            return false;
        running[size_t(o - 1)] = r;
        return true;
    }
    void apiSetAllRunning(bool r) override
    {
        for (size_t i = 0; i < running.size(); ++i)
            running[i] = r;
    }
    bool apiSetTransition(int o, bool m, int ms) override
    {
        if (o < 1 || o > int(program.size()))
            return false;
        mix = m;
        mixMs = ms;
        return true;
    }
    QJsonArray apiPresets() override
    {
        QJsonArray a;
        for (const P& p : presets)
            a.append(QJsonObject{{QStringLiteral("id"), p.id}, {QStringLiteral("name"), p.name}});
        return a;
    }
    QJsonObject apiSavePreset(const QString& name) override
    {
        presets.push_back({nextId++, name, program});
        return QJsonObject{{QStringLiteral("id"), presets.back().id}, {QStringLiteral("name"), name}};
    }
    bool apiRecallPreset(int id) override
    {
        for (const P& p : presets)
            if (p.id == id) {
                program = p.program;
                return true;
            }
        return false;
    }
    int audio = -1; // last audio source set, 0 = auto
    bool apiSetAudioSource(int output, int input) override
    {
        if (output != 1 || input > 3)
            return false;
        audio = input;
        return true;
    }
    bool asOn = false; // input "Active Speaker (NDI)" of output 1 (input 4 after 3 Teams inputs)
    QString asSource;
    int asDelay = 0;
    QJsonObject apiNdiSources() override
    {
        return {{QStringLiteral("runtime"), true},
                {QStringLiteral("sources"), QJsonArray{QStringLiteral("PC (MS Teams - Active Speaker)")}}};
    }
    QJsonObject apiActiveSpeaker(int output) override
    {
        if (output != 1)
            return {};
        return {{QStringLiteral("enabled"), asOn}, {QStringLiteral("source"), asSource},
                {QStringLiteral("delayMs"), asDelay}, {QStringLiteral("input"), asOn ? 4 : 0}};
    }
    int apiSetActiveSpeaker(int output, const QJsonValue& enabled, const QJsonValue& source, int delayMs) override
    {
        if (output != 1)
            return 404;
        if (enabled.isBool())
            asOn = enabled.toBool();
        if (source.isString())
            asSource = source.toString();
        if (delayMs >= 0)
            asDelay = delayMs;
        return 0;
    }
    QJsonObject apiSnapshot(int output) override
    {
        if (output != 1)
            return {};
        return {{QStringLiteral("file"), QStringLiteral("snapshot.png")}, {QStringLiteral("width"), 1920}};
    }
    bool apiDeletePreset(int id) override
    {
        for (size_t i = 0; i < presets.size(); ++i)
            if (presets[i].id == id) {
                presets.erase(presets.begin() + long(i));
                return true;
            }
        return false;
    }
};

struct Reply {
    int status = 0;
    QJsonObject json;
};

// one HTTP request; the event loop runs while waiting so the server (same thread) can answer
Reply request(quint16 port, const QByteArray& method, const QByteArray& path, const QByteArray& body = {},
              const QByteArray& token = {})
{
    QTcpSocket s;
    s.connectToHost(QStringLiteral("127.0.0.1"), port);
    QElapsedTimer t;
    t.start();
    while (s.state() != QAbstractSocket::ConnectedState && t.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QByteArray req = method + ' ' + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    if (!token.isEmpty())
        req += "X-Api-Token: " + token + "\r\n";
    if (!body.isEmpty())
        req += "Content-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n";
    req += "\r\n" + body;
    s.write(req);
    QByteArray data;
    while (s.state() != QAbstractSocket::UnconnectedState && t.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        data += s.readAll();
    }
    data += s.readAll();
    Reply r;
    const int sp = data.indexOf(' ');
    if (sp > 0)
        r.status = data.mid(sp + 1, 3).toInt();
    const int bodyStart = data.indexOf("\r\n\r\n");
    if (bodyStart > 0)
        r.json = QJsonDocument::fromJson(data.mid(bodyStart + 4)).object();
    return r;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationVersion(QStringLiteral("test"));
    FakeController c;
    ApiServer server(&c);
    CHECK(server.start(0, false, QString())); // port 0: a free port
    const quint16 port = server.port();
    std::printf("API test server on port %u\n", unsigned(port));

    Reply r = request(port, "GET", "/api/state");
    CHECK(r.status == 200);
    CHECK(r.json.value(QStringLiteral("ok")).toBool());
    CHECK(r.json.value(QStringLiteral("outputs")).toArray().size() == 2);

    // program switching
    r = request(port, "POST", "/api/outputs/1/program", R"({"input": 3})");
    CHECK(r.status == 200 && c.program[0] == 3);
    r = request(port, "GET", "/api/outputs/1/program/2");
    CHECK(r.status == 200 && c.program[0] == 2);
    r = request(port, "GET", "/api/outputs/1/program/4"); // only 3 inputs
    CHECK(r.status == 404 && c.program[0] == 2);
    r = request(port, "GET", "/api/outputs/9/program/1");
    CHECK(r.status == 404);
    r = request(port, "POST", "/api/outputs/1/program", R"({"input": 0})");
    CHECK(r.status == 400);
    r = request(port, "POST", "/api/outputs/1/program", "not json");
    CHECK(r.status == 400);
    r = request(port, "DELETE", "/api/outputs/1/program/1");
    CHECK(r.status == 405);

    // start / pause
    r = request(port, "POST", "/api/outputs/2/start");
    CHECK(r.status == 200 && c.running[1]);
    r = request(port, "POST", "/api/pause-all");
    CHECK(r.status == 200 && !c.running[0] && !c.running[1]);
    r = request(port, "GET", "/api/start-all");
    CHECK(r.status == 200 && c.running[0] && c.running[1]);
    r = request(port, "POST", "/api/outputs/1/pause");
    CHECK(r.status == 200 && !c.running[0] && c.running[1]);

    // transition
    r = request(port, "POST", "/api/outputs/1/transition", R"({"type": "mix", "durationMs": 700})");
    CHECK(r.status == 200 && c.mix && c.mixMs == 700);
    r = request(port, "POST", "/api/outputs/1/transition", R"({"type": "wipe"})");
    CHECK(r.status == 400);

    // sound source
    r = request(port, "POST", "/api/outputs/1/audio", R"({"source": 2})");
    CHECK(r.status == 200 && c.audio == 2);
    r = request(port, "POST", "/api/outputs/1/audio", R"({"source": "auto"})");
    CHECK(r.status == 200 && c.audio == 0);
    r = request(port, "GET", "/api/outputs/1/audio/3");
    CHECK(r.status == 200 && c.audio == 3);
    r = request(port, "POST", "/api/outputs/1/audio", R"({"source": "loud"})");
    CHECK(r.status == 400);
    // input "Active Speaker (NDI)": sources, switch on, program alias, invalid values
    r = request(port, "GET", "/api/ndi/sources");
    CHECK(r.status == 200 && r.json.value(QStringLiteral("sources")).toArray().size() == 1);
    r = request(port, "POST", "/api/outputs/1/program/activespeaker");
    CHECK(r.status == 404); // not added yet
    r = request(port, "POST", "/api/outputs/1/activespeaker", R"j({"enabled": true, "delayMs": 80})j");
    CHECK(r.status == 200 && c.asOn && c.asDelay == 80 && c.asSource.isEmpty());
    r = request(port, "GET", "/api/outputs/1/activespeaker");
    CHECK(r.status == 200 && r.json.value(QStringLiteral("activeSpeaker")).toObject().value(QStringLiteral("input")).toInt() == 4);
    r = request(port, "GET", "/api/outputs/1/program/activespeaker");
    CHECK(r.status == 200 && c.program[0] == 4);
    r = request(port, "POST", "/api/outputs/1/activespeaker", R"j({"source": "PC (MS Teams - Active Speaker)"})j");
    CHECK(r.status == 200 && c.asSource.contains(QStringLiteral("Active Speaker")));
    r = request(port, "POST", "/api/outputs/1/activespeaker", R"j({"delayMs": 900})j");
    CHECK(r.status == 400);
    r = request(port, "POST", "/api/outputs/1/activespeaker", R"j({"enabled": "yes"})j");
    CHECK(r.status == 400);
    r = request(port, "GET", "/api/outputs/7/activespeaker");
    CHECK(r.status == 404);
    r = request(port, "POST", "/api/outputs/1/activespeaker", R"j({"enabled": false})j");
    CHECK(r.status == 200 && !c.asOn);
    request(port, "GET", "/api/outputs/1/program/2"); // as before, for the preset test below
    r = request(port, "POST", "/api/outputs/1/audio/9");
    CHECK(r.status == 404);

    // diagnostics snapshot
    r = request(port, "POST", "/api/outputs/1/snapshot");
    CHECK(r.status == 200 && r.json.value(QStringLiteral("snapshot")).toObject().value(QStringLiteral("width")).toInt() == 1920);
    r = request(port, "POST", "/api/outputs/2/snapshot");
    CHECK(r.status == 404);

    // presets
    r = request(port, "POST", "/api/presets", R"({"name": "Panel"})");
    CHECK(r.status == 200);
    const int id = r.json.value(QStringLiteral("preset")).toObject().value(QStringLiteral("id")).toInt();
    CHECK(id == 1);
    request(port, "GET", "/api/outputs/1/program/1");
    CHECK(c.program[0] == 1);
    r = request(port, "POST", "/api/presets/1/recall");
    CHECK(r.status == 200 && c.program[0] == 2);
    r = request(port, "GET", "/api/presets");
    CHECK(r.status == 200 && r.json.value(QStringLiteral("presets")).toArray().size() == 1);
    r = request(port, "DELETE", "/api/presets/1");
    CHECK(r.status == 200 && c.presets.empty());
    r = request(port, "POST", "/api/presets/1/recall");
    CHECK(r.status == 404);

    // unknown paths
    r = request(port, "GET", "/nothing");
    CHECK(r.status == 404);
    r = request(port, "GET", "/api/outputs/1/fly");
    CHECK(r.status == 404);

    // token
    CHECK(server.start(0, false, QStringLiteral("s3cret")));
    const quint16 port2 = server.port();
    r = request(port2, "GET", "/api/state");
    CHECK(r.status == 401);
    r = request(port2, "GET", "/api/state", {}, "wrong");
    CHECK(r.status == 401);
    r = request(port2, "GET", "/api/state", {}, "s3cret");
    CHECK(r.status == 200);
    r = request(port2, "GET", "/api/outputs/2/program/1?token=s3cret");
    CHECK(r.status == 200);
    server.stop();

    if (g_failures == 0)
        std::printf("REST API: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
