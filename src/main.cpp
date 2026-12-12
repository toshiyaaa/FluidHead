#include "core/Lang.h"
#include "ui/LanguageDialog.h"
#include "ui/MainWindow.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QIcon>
#include <QSettings>
#include <QTranslator>

#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#include <timeapi.h>
#endif

namespace {

// Also translates Qt's own texts (Cancel, Yes / No, context menus of the text fields).
void applyLanguage(QApplication &app, QTranslator &qtTexts, fh::Language l)
{
    fh::setLanguage(l);
    app.removeTranslator(&qtTexts);
    if (l == fh::Language::Japanese && qtTexts.load(QStringLiteral(":/i18n/qtbase_ja.qm"))) app.installTranslator(&qtTexts);
}

} // namespace

int main(int argc, char *argv[])
{
#ifdef Q_OS_WIN
    // 1 ms timer resolution: the control loop sends speed commands every 30 ms.
    timeBeginPeriod(1);
#endif
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("FluidHead"));
    QApplication::setApplicationName(QStringLiteral("FluidHead"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/fluidhead.ico")));
    fh::applyTheme(app);

    // Closing the language dialog, or the window while it is rebuilt, must not end the application.
    QApplication::setQuitOnLastWindowClosed(false);
    const QString languageKey = QStringLiteral("language");
    if (!QSettings().contains(languageKey)) {
        fh::LanguageDialog dlg;
        dlg.exec();  // closed without choosing: English
        QSettings().setValue(languageKey, fh::languageCode(dlg.chosen()));
    }

    QTranslator qtTexts;
    const QStringList args = QApplication::arguments();
    QString file = args.size() > 1 ? args.at(1) : QString();
    QByteArray geometry;
    int rc = 0;
    do {
        applyLanguage(app, qtTexts, fh::languageFromCode(QSettings().value(languageKey).toString()));
        auto w = std::make_unique<fh::MainWindow>();
        if (!file.isEmpty()) w->openFile(file);
        if (!geometry.isEmpty()) w->restoreGeometry(geometry);  // includes maximized / full screen
        w->show();
        QApplication::setQuitOnLastWindowClosed(true);
        rc = app.exec();
        QApplication::setQuitOnLastWindowClosed(false);
        file = w->filePath();
        geometry = w->saveGeometry();
    } while (rc == fh::MainWindow::kRebuildForLanguage);
#ifdef Q_OS_WIN
    timeEndPeriod(1);
#endif
    return rc;
}
