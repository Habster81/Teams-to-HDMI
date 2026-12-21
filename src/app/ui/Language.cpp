// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "Language.h"

#include <QCoreApplication>
#include <QDir>
#include <QLibraryInfo>
#include <QLocale>
#include <QSettings>
#include <QTranslator>

namespace thdmi {

namespace {
QTranslator* g_app = nullptr;
QTranslator* g_qt = nullptr;
QString g_setting;
} // namespace

QString currentLanguageSetting() { return g_setting; }

void applyLanguage(const QString& code)
{
    g_setting = code;
    QString lang = code;
    if (lang.isEmpty())
        lang = QLocale::system().name().section(QLatin1Char('_'), 0, 0);
    if (lang != QLatin1String("de"))
        lang = QStringLiteral("en"); // source language

    auto* app = QCoreApplication::instance();
    for (QTranslator** t : {&g_app, &g_qt}) {
        if (*t) {
            app->removeTranslator(*t);
            delete *t;
            *t = nullptr;
        }
    }
    if (lang == QLatin1String("de")) {
        g_app = new QTranslator(app);
        if (g_app->load(QStringLiteral(":/i18n/teamshdmioutput_de.qm")))
            app->installTranslator(g_app);
        // Qt's own texts (standard dialogs). Deployed next to the exe by windeployqt.
        g_qt = new QTranslator(app);
        const QStringList dirs = {QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("translations")),
                                  QLibraryInfo::path(QLibraryInfo::TranslationsPath)};
        for (const QString& d : dirs)
            if (g_qt->load(QStringLiteral("qtbase_de"), d)) {
                app->installTranslator(g_qt);
                break;
            }
    }
    QLocale::setDefault(QLocale(lang == QLatin1String("de") ? QLocale::German : QLocale::English));
    // install/removeTranslator send QEvent::LanguageChange to every widget -> retranslateUi()
}

} // namespace thdmi
