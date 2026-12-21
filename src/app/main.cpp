// Teams-to-HDMIOutput-Tool - offers the HDMI outputs of this computer to Microsoft Teams as video hardware outputs
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "ui/Language.h"
#include "ui/MainWindow.h"
#include "ui/SettingsDialog.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPalette>
#include <QSettings>
#include <QStyleFactory>
#include <QTimer>

static void applyDarkTheme(QApplication& app)
{
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QPalette p;
    const QColor window(30, 30, 33), base(18, 18, 20), text(215, 215, 218), dim(120, 120, 125);
    p.setColor(QPalette::Window, window);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, base);
    p.setColor(QPalette::AlternateBase, window);
    p.setColor(QPalette::ToolTipBase, base);
    p.setColor(QPalette::ToolTipText, text);
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, QColor(42, 42, 46));
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::Highlight, QColor(70, 110, 170));
    p.setColor(QPalette::HighlightedText, Qt::white);
    p.setColor(QPalette::Link, QColor(110, 160, 230));
    p.setColor(QPalette::Disabled, QPalette::Text, dim);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, dim);
    p.setColor(QPalette::Disabled, QPalette::WindowText, dim);
    app.setPalette(p);
    app.setStyleSheet(QStringLiteral(
        "QGroupBox { font-weight: bold; border: 1px solid #3a3a40; border-radius: 4px; margin-top: 10px; padding-top: 6px; }"
        "QGroupBox::title { subcontrol-origin: margin; left: 8px; padding: 0 4px; }"
        "QGroupBox QLabel, QGroupBox QCheckBox, QGroupBox QPushButton, QGroupBox QLineEdit, QGroupBox QComboBox { font-weight: normal; }"
        "QLabel#hint { color: #8c8c92; }"
        "QLabel#resources { color: #b4b4ba; background: #1e1e22; border: 1px solid #2c2c32; border-radius: 4px; padding: 4px 8px; }"
        "QLabel#warn { color: #e0a040; }"
        "QLabel#banner { padding: 8px 10px; border-radius: 4px; background: #23262d; }"
        "QLabel#banner[state=\"ok\"] { background: #1d2b22; border: 1px solid #2f5a3c; }"
        "QLabel#banner[state=\"error\"] { background: #3a2020; border: 1px solid #7a3434; }"
        "QCheckBox::indicator { width: 13px; height: 13px; border: 1px solid #8a8a90; border-radius: 2px;"
        " background: #121214; }"
        "QCheckBox::indicator:checked { background: #4f7fc0; border-color: #9cc0f0; }"
        // mixer source buttons: red = program (tally), bottom line = signal from Teams
        "QPushButton#source { padding: 3px 8px; border: 1px solid #3a3a40; border-bottom: 3px solid #3a3a40;"
        " border-radius: 3px; background: #2a2a2e; }"
        "QPushButton#source:hover { background: #34343a; }"
        "QPushButton#source:checked { background: #b02a2a; border-color: #e05050; color: white; }"
        "QPushButton#source[signal=\"live\"] { border-bottom-color: #5ac48a; }"
        "QPushButton#source[signal=\"connected\"] { border-bottom-color: #e0a040; }"
        "QPushButton#source[signal=\"none\"] { border-bottom-color: #5a2a2a; }"));
}

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("Habster"));
    QApplication::setApplicationName(QStringLiteral("Teams-to-HDMIOutput-Tool"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));
    QApplication::setApplicationVersion(QStringLiteral(THDMI_VERSION));
    QApplication::setQuitOnLastWindowClosed(false); // the tray keeps the outputs running

    QCommandLineParser cli;
    cli.addHelpOption();
    cli.addVersionOption();
    QCommandLineOption lang(QStringLiteral("lang"), QStringLiteral("Language (de/en)"), QStringLiteral("code"));
    QCommandLineOption minimized(QStringLiteral("minimized"), QStringLiteral("Start minimised (autostart)"));
    QCommandLineOption shot(QStringLiteral("screenshot"), QStringLiteral("Save a screenshot and quit"),
                            QStringLiteral("file"));
    QCommandLineOption shotSettings(QStringLiteral("screenshot-settings"),
                                    QStringLiteral("Save a screenshot of the settings dialog and quit (manual)"),
                                    QStringLiteral("file"));
    QCommandLineOption noUpdate(QStringLiteral("no-update-check"), QStringLiteral("Skip the update check"));
    cli.addOptions({lang, minimized, shot, shotSettings, noUpdate});
    cli.process(app);
    const bool screenshot = cli.isSet(shot) || cli.isSet(shotSettings);

    // one instance only: a second start brings the running window to the front
    const QString serverName = QStringLiteral("TeamsToHdmiOutputTool-") + qEnvironmentVariable("USERNAME");
    if (!screenshot) {
        QLocalSocket probe;
        probe.connectToServer(serverName);
        if (probe.waitForConnected(500)) {
            probe.write("show");
            probe.waitForBytesWritten(500);
            return 0;
        }
    }

    applyDarkTheme(app);
    QString language = QSettings().value(QStringLiteral("language")).toString();
    if (!QSettings().contains(QStringLiteral("language"))) {
        // default chosen in the installer (written next to the exe)
        const QSettings defaults(QCoreApplication::applicationDirPath() + QStringLiteral("/defaults.ini"),
                                 QSettings::IniFormat);
        language = defaults.value(QStringLiteral("General/language")).toString();
    }
    thdmi::applyLanguage(cli.isSet(lang) ? cli.value(lang) : language);

    thdmi::MainWindow w(screenshot);
    w.resize(1180, 760);

    QLocalServer server;
    if (!screenshot) {
        QLocalServer::removeServer(serverName);
        server.listen(serverName);
        QObject::connect(&server, &QLocalServer::newConnection, &w, [&server, &w] {
            while (QLocalSocket* s = server.nextPendingConnection()) {
                QObject::connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
                w.showFromTray();
            }
        });
    }

    const bool startMinimized = cli.isSet(minimized) && !screenshot;
    if (!startMinimized)
        w.show();
    w.startupTasks(!screenshot && !cli.isSet(noUpdate), startMinimized);

    if (cli.isSet(shotSettings)) {
        auto* dlg = new thdmi::SettingsDialog(thdmi::AppSettings{}, cli.value(lang), &w);
        dlg->show();
        const QString file = cli.value(shotSettings);
        QTimer::singleShot(800, dlg, [dlg, file] {
            dlg->grab().save(file);
            QApplication::quit();
        });
    }
    if (cli.isSet(shot)) {
        const QString file = cli.value(shot);
        QTimer::singleShot(1500, &w, [&w, file] {
            w.grab().save(file);
            QApplication::quit();
        });
    }
    return app.exec();
}
