#include <QLoggingCategory>
#include "media.h"
#include <QFileInfo>
#include <QDBusInterface>
// Bookiro reader and audio library.

#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include "backend.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    QGuiApplication app(argc, argv);
    QLoggingCategory::setFilterRules("qt.multimedia.ffmpeg*.debug=false\nqt.multimedia.ffmpeg*.info=false");
    app.setApplicationName("bookiro");
    app.setApplicationVersion("0.4.0");

    // Matches the window to bookiro.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("bookiro");
    app.setWindowIcon(QIcon(":/bookiro.png"));

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    Backend backend;

    auto bus = QDBusConnection::sessionBus();
    const QString service = "io.github.trollieske.Bookiro";
    const QString path = "/io/github/trollieske/Bookiro";
    const bool preview = qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT");
    if (!preview && bus.isConnected()) {
        // Whoever holds the name must already answer, so the object goes first.
        bus.registerObject(path, &backend, QDBusConnection::ExportScriptableSlots);
        if (!bus.registerService(service)) {
            bus.unregisterObject(path);
            QStringList paths;
            if (app.arguments().contains("--compact")) paths << "--compact";
            for (const auto &arg : app.arguments().mid(1))
                if (!arg.startsWith("--")) paths << QFileInfo(arg).absoluteFilePath();
            QDBusInterface instance(service, path, service, bus);
            if (instance.call("OpenFiles", paths).type() == QDBusMessage::ReplyMessage) return 0;
            return 1;
        }
    }

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
            {
                auto *panel = window->findChild<QQuickWindow *>("pocket");
                (panel && panel->isVisible() ? panel : window)->grabWindow().save(shot);
            }
            QCoreApplication::exit(0);
        });
    }

    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (!preview && window && bus.registerService("org.mpris.MediaPlayer2.bookiro")) {
        new MediaRoot(window);
        new Media(window);
        bus.registerObject("/org/mpris/MediaPlayer2", window, QDBusConnection::ExportAdaptors);
    }
    const int code = app.exec();
    // A last sync may still be running. A new Bookiro can start meanwhile.
    if (!preview) {
        bus.unregisterService("org.mpris.MediaPlayer2.bookiro");
        bus.unregisterService(service);
    }
    return code;
}
