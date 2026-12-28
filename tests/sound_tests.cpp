#include <QGuiApplication>
#include <QLoggingCategory>
#include <QPointingDevice>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QtTest>
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QPlaybackOptions>
#endif

#include "backend.h"
#include "ears.h"
#include "media.h"
#include "theme.h"
#include "translator.h"
#include "waveform.h"

// What a person hears, not what the player says about itself. Everything is
// done with a pointer or keys on the real window, and listened to on a sound
// server of our own.
static Ears *ears = nullptr;

struct Host {
    QTemporaryDir dir;
    QProcess process;
    int port = 0;
    bool open() {
        process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        bind(process);
        process.start("python3", {"-B", QString(PODCAST_HOST), dir.path()});
        if (!process.waitForReadyRead(5000)) return false;
        port = process.readLine().trimmed().toInt();
        return port > 0;
    }
    ~Host() {
        process.kill();
        process.waitForFinished(2000);
    }
    QString url(const QString &path) const { return QString("http://127.0.0.1:%1/%2").arg(port).arg(path); }
    void mood(const QByteArray &mood) {
        QFile file(dir.filePath("mood"));
        if (file.open(QIODevice::WriteOnly)) file.write(mood);
    }
    int asked(const QByteArray &path) const {
        QFile file(dir.filePath("asked"));
        return file.open(QIODevice::ReadOnly) ? file.readAll().count(path + ' ') : 0;
    }
    void feed(const QStringList &ways, const QString &name) {
        QByteArray rss = "<rss><channel><title>Tones</title>";
        for (const auto &way : ways)
            rss += "<item><title>" + way.toUtf8() + "</title><guid>" + way.toUtf8() + "</guid><enclosure type=\"audio/mpeg\" url=\""
                + (way.startsWith("http") ? way.toHtmlEscaped() : url(way + "/" + name)).toUtf8() + "\"/></item>";
        QFile file(dir.filePath("feed.rss"));
        if (file.open(QIODevice::WriteOnly)) file.write(rss + "</channel></rss>");
    }
};

// The app as it is, with the real worker and settings of its own.
struct App {
    QTemporaryDir dir;
    Translator translator{dir.path() + "/language"};
    Theme theme{dir.path()};
    Backend backend;
    QStringList warnings;
    QQmlApplicationEngine engine;
    QQuickWindow *window = nullptr;
    App() {
        for (const auto &row : backend.library()) backend.remove(row.toMap()["key"].toString());
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors) warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Bookiro/Main.qml"));
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        window->resize(1300, 800);
        window->requestActivate();
    }
    bool add(const QString &op, const QString &source) {
        QSignalSpy done(&backend, &Backend::result);
        backend.run(op, source);
        return QTest::qWaitFor([&] { return !done.isEmpty(); }, 20000);
    }
    QVariantMap row(const QString &title) const {
        for (const auto &row : backend.library())
            if (row.toMap()["title"].toString() == title) return row.toMap();
        return {};
    }
    // The start itself is not under test here; the buttons are.
    void play(const QString &title) { QMetaObject::invokeMethod(window, "openItem", Q_ARG(QVariant, row(title))); }
    // Qt waits 20 seconds for a line that says nothing. Three will do here.
    bool hurry(const QString &title) {
        play(title);
        if (!player()) return false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        QPlaybackOptions options;
        options.setNetworkTimeout(std::chrono::seconds(3));
        player()->setProperty("playbackOptions", QVariant::fromValue(options));
#endif
        return click("Close player");
    }
    bool shows(const QString &text) const {
        const std::function<bool(QQuickItem *)> look = [&](QQuickItem *from) {
            for (auto *child : from->childItems())
                if (child->isVisible() && (child->property("text").toString() == text || look(child))) return true;
            return false;
        };
        return look(seen()->contentItem());
    }
    QObject *player() const { return window->property("player").value<QObject *>(); }
    double at() const { return player()->property("position").toDouble(); }
    bool playing() const { return player()->property("playing").toBool(); }
    QString note() const { return window->property("message").toString(); }
    void show(const QString &view) {
        // Asked for once more, the panel would hide.
        if (view != "compact" || seen() == window)
            QMetaObject::invokeMethod(window, "present", Q_ARG(QVariant, view == "compact"));
        if (view != "compact") window->resize(view == "wide" ? 1300 : view == "medium" ? 900 : 480, 760);
        QTest::qWait(250);
    }
    void sheet(bool open) {
        QMetaObject::invokeMethod(window->findChild<QObject *>("nowPlaying"), open ? "open" : "close");
        QTest::qWait(500);
    }
    QQuickWindow *seen() const {
        auto *pocket = window->findChild<QQuickWindow *>("pocket");
        return pocket && pocket->isVisible() ? pocket : window;
    }
    // Controls by the name a screen reader gives them, the front one first.
    QQuickItem *control(const QString &name, bool sheet = false) const {
        QList<QQuickItem *> found;
        const std::function<void(QQuickItem *, bool)> look = [&](QQuickItem *from, bool above) {
            for (auto *child : from->childItems()) {
                if (!child->isVisible()) continue;
                const bool top = above || child->inherits("QQuickPopupItem");
                if (top == sheet && child->isEnabled() && child->width() > 0
                    && (spoken(child) == name || child->objectName() == name))
                    found << child;
                look(child, top);
            }
        };
        look(seen()->contentItem(), false);
        return found.value(0);
    }
    static QString spoken(QQuickItem *of) {
        const QVariant tip = of->property("tip");
        if (tip.isValid() && !tip.toString().isEmpty()) return tip.toString();
        auto *said = QAccessible::queryAccessibleInterface(of);
        if (!of->inherits("QQuickAbstractButton")) return {};
        const QString name = said ? said->text(QAccessible::Name) : QString();
        return name.isEmpty() ? of->property("text").toString() : name;
    }
    static QPoint middle(QQuickItem *of) { return of->mapToScene({of->width() / 2, of->height() / 2}).toPoint(); }
    bool click(const QString &name, bool sheet = false, bool finger = false) {
        auto *target = control(name, sheet);
        if (!target) return false;
        press(target, finger);
        return true;
    }
    static void press(QQuickItem *target, bool finger = false) {
        static auto *touch = QTest::createTouchDevice();
        const QPoint at = middle(target);
        if (finger) {
            QTest::touchEvent(target->window(), touch).press(0, at);
            QTest::qWait(30);
            QTest::touchEvent(target->window(), touch).release(0, at);
        } else {
            QTest::mouseMove(target->window(), at);
            QTest::mouseClick(target->window(), Qt::LeftButton, {}, at);
        }
    }
};

class SoundTests : public QObject {
    Q_OBJECT
    QTemporaryDir settings;
    Host host;
    // Its pitch says which second it is: 300 Hz and 10 more for each.
    static double pitchAt(double ms) { return 300 + 10 * std::floor(ms / 1000); }
    static double secondOf(double pitch) { return (pitch - 300) / 10; }
    QString tones;
    bool make(const QString &path, const QStringList &how, int seconds = 200) {
        return QProcess::execute("ffmpeg", QStringList{"-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
                                                       QString("aevalsrc=0.3*sin(2*PI*(300+10*floor(t))*t):s=44100:d=%1").arg(seconds)}
                                               + how + QStringList{path}) == 0;
    }
    static bool heard(double from, double least = 0.05, int within = 8000) {
        return QTest::qWaitFor([&] { return ears->lastSound(from, least) >= 0; }, within);
    }
    // The place in the tones that is heard now.
    static double second() {
        QTest::qWait(400);
        return secondOf(ears->pitch(ears->now() - 200));
    }
    static void hush() { QTest::qWait(400); }

private slots:
    void initTestCase() {
        if (!ears) QSKIP("PipeWire, WirePlumber and pw-record are needed to listen");
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed to make the sound");
        if (!ears->open()) QSKIP("The sound server did not start");
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, settings.path());
        qputenv("XDG_CACHE_HOME", settings.filePath("cache").toUtf8());
        QQuickStyle::setStyle("Material");
        registerPlayback();
        QVERIFY(host.open());
        tones = settings.filePath("Tones");
        QDir().mkpath(tones);
        QVERIFY(make(tones + "/One.mp3", {"-b:a", "64k"}));
        // Heavy enough that little of it is waiting when the line goes down.
        QVERIFY(make(host.dir.filePath("tone.mp3"), {"-b:a", "320k"}));
        host.feed({"ok", "plain", "hop", "gone", "403", "slow", "picky"}, "tone.mp3");
    }
    void cleanup() { host.mood(""); }

    // Silent, and still silent a while later.
    void pauseIsSilence() {
        App app;
        QVERIFY(app.add("scan", tones));
        QVERIFY(app.add("feed", host.url("ok/feed.rss")));
        for (const QString what : {"One", "ok"})
            for (const QString view : {"wide", "medium", "narrow", "compact"})
                for (const bool sheet : {false, true}) {
                    if (what == "ok" && view != "wide") continue;
                    const auto where = qPrintable(what + " " + view + (sheet ? " sheet" : ""));
                    app.show(view);
                    app.window->setProperty("pace", sheet ? 1.5 : 1);
                    double from = ears->now();
                    app.play(what);
                    QVERIFY2(heard(from), where);
                    app.sheet(sheet);
                    QVERIFY2(app.click("Play or pause", sheet, sheet), where);
                    hush();
                    from = ears->now();
                    QTest::qWait(700);
                    QVERIFY2(ears->lastSound(from) < 0, where);
                    from = ears->now();
                    QVERIFY(app.click("Play or pause", sheet));
                    QVERIFY2(heard(from), where);
                    app.sheet(false);
                    QVERIFY2(app.click("Close player"), where);
                    hush();
                    from = ears->now();
                    QTest::qWait(200);
                    QVERIFY2(ears->lastSound(from) < 0, where);
                }
        QCOMPARE(app.warnings, QStringList());
    }

    // Paused for a while, it lets the speakers sleep, and Play wakes them.
    void aLongPauseLetsTheSpeakersSleep() {
        App app;
        QVERIFY(app.add("scan", tones));
        app.backend.save("audio" + app.row("One")["key"].toString(), 20000);
        double from = ears->now();
        app.play("One");
        QVERIFY(heard(from));
        QVERIFY(ears->held());
        for (int round = 0; round < 2; ++round) {
            QVERIFY(app.click("Play or pause"));
            QTRY_VERIFY_WITH_TIMEOUT(!ears->held(), 15000);
            const double at = app.at();
            from = ears->now();
            QVERIFY(app.click("Play or pause"));
            QVERIFY(heard(from));
            QTest::qWait(300);
            QVERIFY2(std::abs(secondOf(ears->pitch(from + 200)) - at / 1000) < 2, qPrintable(QString::number(secondOf(ears->pitch(from + 200)))));
        }
        QCOMPARE(app.warnings, QStringList());
    }

    // The line goes down in the middle and comes back.
    void lostLineComesBack() {
        App app;
        QVERIFY(app.add("feed", host.url("ok/feed.rss")));
        app.backend.save("audio" + app.row("ok")["key"].toString(), 2000);
        double from = ears->now();
        app.play("ok");
        QVERIFY(heard(from));
        const auto stuck = [&] { return app.window->property("stuck").toBool(); };
        host.mood("drop");
        QVERIFY(QTest::qWaitFor([&] { return ears->lastSound(ears->now() - 1500) < 0; }, 20000));
        const bool told = QTest::qWaitFor([&] { return stuck() && app.window->property("tries").toInt() > 1; }, 10000);
        const QString state = app.window->property("playState").toString();
        const double lost = app.window->property("mediaPosition").toDouble();
        // By itself, and where it was.
        host.mood("");
        from = ears->now();
        QVERIFY(heard(from, 0.05, 20000));
        QVERIFY(told);
        QCOMPARE(state, "Paused");
        QVERIFY(lost > 2000);
        QTRY_VERIFY(!stuck());
        from = ears->now();
        QTest::qWait(400);
        QVERIFY2(std::abs(secondOf(ears->pitch(from + 100)) - lost / 1000) < 4, qPrintable(QString::number(secondOf(ears->pitch(from + 100)))));

        // Pause while it waits, and it stays silent when the line is back.
        host.mood("drop");
        QTRY_VERIFY_WITH_TIMEOUT(stuck() && app.window->property("tries").toInt() > 1, 20000);
        QVERIFY(app.click("Play or pause"));
        host.mood("");
        QVERIFY(!stuck());
        from = ears->now();
        QTest::qWait(4000);
        QVERIFY(ears->lastSound(from) < 0);
        QVERIFY(app.click("Play or pause"));
        QVERIFY(heard(from));
        QCOMPARE(app.warnings, QStringList());
    }

    // A far place on a slow line takes its time, and is left to arrive.
    void aSlowLineArrives() {
        App app;
        QVERIFY(app.add("feed", host.url("ok/feed.rss")));
        app.backend.save("audio" + app.row("ok")["key"].toString(), 50000);
        const int asked = host.asked("/ok/tone.mp3");
        const double from = ears->now();
        app.play("ok");
        QVERIFY(QTest::qWaitFor([&] { return app.shows("Waiting for the connection"); }, 10000));
        QVERIFY(heard(from, 0.05, 90000));
        QVERIFY2(std::abs(second() - 50) < 3, qPrintable(QString::number(second())));
        QCOMPARE(host.asked("/ok/tone.mp3"), asked + 1);
        QTRY_VERIFY_WITH_TIMEOUT(!app.shows("Waiting for the connection"), 10000);
        QCOMPARE(app.warnings, QStringList());
    }

    // A line that says nothing more, though it stays open, is given up by Qt.
    void aDeadLineComesBack_data() {
        QTest::addColumn<int>("place");
        QTest::addColumn<int>("after");
        QTest::newRow("before it opens") << 5000 << 0;
        QTest::newRow("on the way to the place") << 25000 << 3000;
        QTest::newRow("in the middle") << 5000 << -1;
    }
    void aDeadLineComesBack() {
#if QT_VERSION < QT_VERSION_CHECK(6, 10, 0)
        QSKIP("Before 6.10 Qt waits for such a line for ever");
#endif
        QFETCH(int, place);
        QFETCH(int, after);
        App app;
        QVERIFY(app.add("feed", host.url("ok/feed.rss")));
        QVERIFY(app.hurry("ok"));
        app.backend.save("audio" + app.row("ok")["key"].toString(), place);
        double from = ears->now();
        if (!after) host.mood("stall");
        app.play("ok");
        if (after < 0) QVERIFY(heard(from));
        else QTest::qWait(after);
        host.mood("stall");
        QVERIFY(QTest::qWaitFor([&] { return app.shows("Waiting for the connection"); }, 20000));
        QVERIFY(app.click("Play or pause"));
        QVERIFY(!app.window->property("going").toBool());
        QVERIFY(!app.window->property("stuck").toBool());
        QVERIFY(app.click("Play or pause"));
        const int asked = host.asked("/ok/tone.mp3");
        QVERIFY(QTest::qWaitFor([&] { return host.asked("/ok/tone.mp3") > asked; }, 20000));
        const double lost = app.window->property("mediaPosition").toDouble() / 1000;
        host.mood("");
        from = ears->now();
        QVERIFY(heard(from, 0.05, 40000));
        QVERIFY2(std::abs(second() - lost) < 4 && lost >= place / 1000 - 1, qPrintable(QString("%1 %2").arg(second()).arg(lost)));
        host.mood("stall");
        QVERIFY(QTest::qWaitFor([&] { return app.shows("Waiting for the connection"); }, 20000));
        QVERIFY(app.click("Close player"));
        QTRY_VERIFY(!app.control("Close player"));
        QCOMPARE(app.warnings, QStringList());
    }

    // Nothing is read in a pause, and that is not a line that is down.
    void aLongPauseIsNoFault() {
        App app;
        QVERIFY(app.add("feed", host.url("ok/feed.rss")));
        QVERIFY(app.hurry("ok"));
        app.backend.save("audio" + app.row("ok")["key"].toString(), 5000);
        double from = ears->now();
        app.play("ok");
        QVERIFY(heard(from));
        QTest::qWait(1000);
        QVERIFY(app.click("Play or pause"));
        const int asked = host.asked("/ok/tone.mp3");
        const double at = app.at() / 1000;
        app.window->setProperty("message", "");
        QTest::qWait(7000);
        from = ears->now();
        QVERIFY(app.click("Play or pause"));
        QVERIFY(heard(from));
        QVERIFY2(std::abs(second() - at) < 2, qPrintable(QString("%1 %2").arg(second()).arg(at)));
        QTest::qWait(5000);
        QVERIFY(ears->lastSound(ears->now() - 500) >= 0);
        QCOMPARE(host.asked("/ok/tone.mp3"), asked);
        QCOMPARE(app.note(), QString());
        QCOMPARE(app.warnings, QStringList());
    }

    // Refused at first. Play asks again.
    void playAsksAgain() {
        App app;
        QVERIFY(app.add("feed", host.url("ok/feed.rss")));
        app.backend.save("audio" + app.row("ok")["key"].toString(), 0);
        host.mood("403");
        app.play("ok");
        QTRY_VERIFY_WITH_TIMEOUT(!app.note().isEmpty() && !app.window->property("going").toBool(), 15000);
        host.mood("");
        const double from = ears->now();
        QVERIFY(app.click("Play or pause"));
        QVERIFY(heard(from));
        QCOMPARE(app.warnings, QStringList());
    }

    // Some hosts turn FFmpeg away by its name.
    void bookiroSaysWhoItIs() {
#ifndef BOOKIRO_STREAM_NAME
        QSKIP("Built without BOOKIRO_STREAM_NAME");
#endif
        App app;
        QVERIFY(app.add("feed", host.url("ok/feed.rss")));
        app.backend.save("audio" + app.row("picky")["key"].toString(), 0);
        const double from = ears->now();
        app.play("picky");
        QVERIFY(heard(from));
        QFile asked(host.dir.filePath("asked"));
        QVERIFY(asked.open(QIODevice::ReadOnly));
        QByteArray name;
        for (const auto &line : asked.readAll().split('\n'))
            if (line.startsWith("/picky/")) name = line;
        QVERIFY2(name.endsWith(" Bookiro/1.2.3 (Linux; Podcast Reader)"), name);
        QCOMPARE(app.warnings, QStringList());
    }
};

int main(int argc, char *argv[]) {
    std::unique_ptr<Ears> own;
    if (Ears::possible()) own = std::make_unique<Ears>();
    ears = own.get();
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QLoggingCategory::setFilterRules("qt.multimedia.ffmpeg*.debug=false\nqt.multimedia.ffmpeg*.info=false");
    QGuiApplication app(argc, argv);
    app.setApplicationVersion("1.2.3");
    SoundTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "sound_tests.moc"
