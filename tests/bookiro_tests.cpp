#include <atomic>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <QAccessible>
#include <QSignalSpy>
#include <QDir>
#include <QFile>
#include <QAccessible>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QMimeData>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QStyleHints>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextDocument>
#include <QAbstractTextDocumentLayout>
#include <QVector4D>
#include <QtEndian>
#include <QtTest>

#include <cmath>
#include <csignal>
#include <functional>
#include <memory>

#include "backend.h"
#include "caller.h"
#include "media.h"
#include "paginator.h"
#include "panel.h"
#include "theme.h"
#include "translator.h"
#include "voice.h"
#include "waveform.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// A notch of the wheel, never older than what came before it. QTest gives each click half a
// second of a clock of its own, and the wheel the real time. After many quick clicks the wheel
// is then in the past, and a Flickable drops it. All that a person does has the same clock.
void rollWheel(QWindow *window, QPointF at, QPoint angle, QPoint pixels = {}) {
    static const QElapsedTimer clock = [] { QElapsedTimer now; now.start(); return now; }();
    QWheelEvent event(at, window->mapToGlobal(at), pixels, angle, Qt::NoButton, {}, Qt::NoScrollPhase, false);
    event.setTimestamp(3600000 + clock.elapsed());
    QCoreApplication::sendEvent(window, &event);
    QCoreApplication::processEvents();
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// Every item with this objectName, for what a wide and a narrow layout both have.
QList<QQuickItem *> items(QQuickItem *from, const QString &name) {
    QList<QQuickItem *> found;
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            found << child;
        found << items(child, name);
    }
    return found;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

// Puts a python3 first on PATH, so a test decides how the worker behaves. The
// script finds its directory in the variable "here".
class FakeWorker {
public:
    explicit FakeWorker(const QByteArray &script) : path(qgetenv("PATH")) {
        write(dir.filePath("python3"), "#!/usr/bin/python3\nimport json, os, signal, subprocess, sys, time\nhere = '"
                                           + dir.path().toUtf8() + "'\njob = json.load(sys.stdin)\n" + script);
        QFile::setPermissions(dir.filePath("python3"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        qputenv("PATH", dir.path().toUtf8() + ":" + path);
    }
    ~FakeWorker() { qputenv("PATH", path); }
    QTemporaryDir dir;

private:
    QByteArray path;
};

// An ffmpeg that does as the test says, or none at all when there is no script.
class FakeFfmpeg {
public:
    explicit FakeFfmpeg(const QByteArray &script = {}) : path(qgetenv("PATH")) {
        if (!script.isEmpty()) {
            write(dir.filePath("ffmpeg"), "#!/bin/bash\nhere='" + dir.path().toUtf8() + "'\n" + script);
            QFile::setPermissions(dir.filePath("ffmpeg"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        }
        qputenv("PATH", dir.path().toUtf8() + (script.isEmpty() ? QByteArray() : ":" + path));
    }
    ~FakeFfmpeg() { qputenv("PATH", path); }
    QTemporaryDir dir;

private:
    QByteArray path;
};

// A mono WAV file. Each pair is how many seconds, and how loud from 0 to 1.
bool writeTone(const QString &path, const QList<std::pair<double, double>> &parts) {
    constexpr int rate = 8000;
    QByteArray sound;
    const auto add = [&](auto value) {
        value = qToLittleEndian(value);
        sound.append(reinterpret_cast<const char *>(&value), sizeof value);
    };
    for (const auto &[seconds, level] : parts)
        for (int i = 0; i < seconds * rate; ++i)
            add(qint16(32000 * level * std::sin(i * 2 * M_PI * 440 / rate)));
    const QByteArray data = sound;
    sound = "RIFF";
    add(quint32(36 + data.size()));
    sound += "WAVEfmt ";
    add(quint32(16));
    add(quint16(1));
    add(quint16(1));
    add(quint32(rate));
    add(quint32(rate * 2));
    add(quint16(2));
    add(quint16(16));
    sound += "data";
    add(quint32(data.size()));
    return write(path, sound + data);
}

// The process ID a fake worker wrote to a file, once the whole line is there.
int pidIn(const QString &path) {
    QFile file(path);
    const QByteArray text = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    return text.endsWith('\n') ? text.trimmed().toInt() : 0;
}

bool alive(int pid) { return pid > 0 && ::kill(pid, 0) == 0; }

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

// Main.qml with a temporary language and theme, shown and focused.
// Hyprland as the panel sees it: a screen of 1200x890 with a titlebar on what floats,
// and one other window. It does what it is told.
struct Hyprland : QLocalServer {
    QTemporaryDir dir;
    QQuickWindow *panel = nullptr;
    QRect at;
    QByteArrayList orders;
    bool lua = true;
    int workspace = 1, current = 1;
    QByteArray active;
    Hyprland() {
        listen(dir.filePath("hypr"));
        connect(this, &QLocalServer::newConnection, this, [this] {
            while (auto *socket = nextPendingConnection())
                connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
                    socket->write(answer(socket->readAll()));
                    socket->disconnectFromServer();
                });
        });
    }
    // As when someone else moves or resizes it.
    void put(QRect to) {
        at = to;
        panel->resize(at.size());
    }
    QByteArray answer(QByteArray asked) {
        if (asked.startsWith("[[BATCH]]j/monitors")) {
            const auto name = QGuiApplication::primaryScreen()->name();
            const QJsonObject space{{"id", current}, {"name", QString::number(current)}};
            const QJsonArray monitors{QJsonObject{{"id", 0}, {"name", name}, {"width", 2400}, {"height", 1780}, {"scale", 2}, {"x", 0}, {"y", 0},
                                                  {"transform", 0}, {"reserved", QJsonArray{0, 0, 0, 0}}, {"focused", true}, {"activeWorkspace", space}}};
            QJsonArray clients{QJsonObject{{"address", "0xb"}, {"pid", 1}, {"initialTitle", "Bookiro compact"}, {"floating", true}}};
            if (panel->isVisible())
                clients << QJsonObject{{"address", "0xa"}, {"pid", QCoreApplication::applicationPid()}, {"initialTitle", "Bookiro compact"}, {"floating", true},
                                       {"monitor", 0}, {"fullscreen", 0}, {"at", QJsonArray{at.x(), at.y()}}, {"size", QJsonArray{at.width(), at.height()}},
                                       {"workspace", QJsonObject{{"id", workspace}}}, {"focusHistoryID", active == "0xa" ? 0 : 1}};
            const auto json = [](const auto &value) { return QJsonDocument(value).toJson(); };
            return json(monitors) + "\n\n\n" + json(clients) + "\n\n\n" + json(QJsonObject{{"address", QString(active)}}) + "\n\n\n" + json(QJsonObject{{"int", 30}});
        }
        QByteArray reply;
        static const QRegularExpression rule("size = '(\\d+) (\\d+)', move = '(\\d+) (\\d+)'"), resize("resize.*?(\\d+)(?:, y = | )(\\d+)[ ,]"),
            move("(?:\\.move|movewindowpixel).*?(-?\\d+)(?:, y = | )(-?\\d+)[ ,]"), space("workspace(?: = '|silent )(\\d+)");
        if (asked.startsWith("[[BATCH]]")) asked = asked.mid(9);
        for (const auto &order : asked.split(';')) {
            orders << order;
            if (order.startsWith("eval")) {
                if (!lua) return "eval is only supported with the lua config manager";
                const auto m = rule.match(order);
                at = QRect(m.captured(3).toInt(), m.captured(4).toInt(), m.captured(1).toInt(), m.captured(2).toInt());
                active = "0xa";
                workspace = current;
            }
            else if (order.contains("hl.") != lua) reply += "invalid dispatcher";
            else if (const auto m = resize.match(order); m.hasMatch()) at.setSize({m.captured(1).toInt(), m.captured(2).toInt()});
            else if (const auto m = space.match(order); m.hasMatch()) workspace = m.captured(1).toInt();
            else if (const auto m = move.match(order); m.hasMatch()) at.moveTo(m.captured(1).toInt(), m.captured(2).toInt());
            else if (order.contains("focus")) active = "0xa";
            reply += "ok\n\n\n";
        }
        QTimer::singleShot(0, panel, [this] { panel->resize(at.size()); });
        return reply;
    }
};

struct Stage {
    QTemporaryDir dir;
    Translator translator{dir.path() + "/language"};
    Theme theme{dir.path()};
    Backend backend;
    QStringList warnings;
    QQmlApplicationEngine engine;
    QQuickWindow *window = nullptr;

    Stage() {
        // Tests share one settings file, so begin with an empty library.
        for (const auto &row : backend.library())
            backend.remove(row.toMap()["key"].toString());
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Bookiro/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        window->resize(1300, 800);
        window->requestActivate();
    }
    bool ready() { return window && QTest::qWaitForWindowActive(window); }
    QQuickItem *find(const QString &name) { return item(window->contentItem(), name); }
    // Text files, each long enough to scroll.
    QString shelve(const QString &name, int count) {
        const QString folder = dir.filePath(name);
        QDir().mkpath(folder);
        for (int i = 0; i < count; ++i) {
            QByteArray text;
            for (int line = 0; line < 60; ++line)
                text += "Line " + QByteArray::number(line) + " of a text that goes on for a good while, so that it wraps in every layout.\n";
            write(folder + QString("/Book %1.txt").arg(i, 4, 10, QChar('0')), text);
        }
        return folder;
    }
    // A novel in a text file. Each sentence knows its number.
    QString novel(const QString &name, int paragraphs, const QString &words = "The snow lay deep over the valley and nobody had been there since the war") {
        QString text;
        for (int i = 0, n = 0; i < paragraphs; ++i) {
            for (int k = 0; k < 2 + i % 5; ++k, ++n)
                text += QString("<%1> %2. ").arg(n).arg(words);
            text = text.trimmed() + "\n\n";
        }
        write(dir.filePath(name + ".txt"), text.toUtf8());
        return dir.filePath(name + ".txt");
    }
    // The text on the page as it is seen, by its place on the paper.
    QQuickItem *page(int side = 0) {
        auto *host = find(side ? "secondPage" : "firstPage");
        for (auto *print : host ? items(host, "print") : QList<QQuickItem *>())
            if (print->isVisible())
                return print;
        return nullptr;
    }
    QString words(int side = 0) {
        auto *print = page(side);
        QString text;
        if (print)
            QMetaObject::invokeMethod(print, "getText", Q_RETURN_ARG(QString, text), Q_ARG(int, 0), Q_ARG(int, print->property("length").toInt()));
        return text;
    }
    bool openNovel(const QString &path) {
        backend.save("bookMode", 1);
        window->setProperty("bookMode", 1);
        backend.run("scan", path);
        return QTest::qWaitFor([&] { return words().size() > 20 && find("book")->property("counted").toBool(); }, 8000);
    }
    double at() { return find("book")->property("at").toDouble(); }
    int leaf() { return find("book")->property("opening").toInt(); }
};

// A page turn over two pages of 400 by 600. Its motion runs wherever canDraw is
// set, while the picture itself needs a graphics chip: see tests/gpu.
struct Turning {
    QStringList warnings;
    QQmlEngine engine;
    QQuickWindow window;
    std::unique_ptr<QQuickItem> leaf;

    explicit Turning(const QByteArray &properties = "canDraw: true") {
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Bookiro\nPageTurn {\n width: 800; height: 600\n"
                          " front: Rectangle { width: 400; height: 600 }\n back: Rectangle { width: 400; height: 600 }\n"
                              + properties + "\n}",
                          QUrl("qrc:/Bookiro/Test.qml"));
        leaf.reset(qobject_cast<QQuickItem *>(component.create()));
        if (!leaf) {
            warnings << component.errorString();
            return;
        }
        leaf->setParentItem(window.contentItem());
        window.resize(800, 600);
        window.show();
    }
    void call(const char *name) { QMetaObject::invokeMethod(leaf.get(), name); }
    void call(const char *name, const QVariant &one) { QMetaObject::invokeMethod(leaf.get(), name, Q_ARG(QVariant, one)); }
    void begin(int way, QPointF at) {
        QMetaObject::invokeMethod(leaf.get(), "begin", Q_ARG(QVariant, way), Q_ARG(QVariant, at));
    }
    bool busy() const { return leaf->property("busy").toBool(); }
    double number(const char *name) const { return leaf->property(name).toDouble(); }
    // Where the shader puts the held point, in pixels.
    QPointF drawn() const {
        const auto bend = leaf->property("bend").value<QVector4D>(), turning = leaf->property("turning").value<QVector4D>();
        const double v = number("grip"), tall = number("tall"), d = bend.x() + bend.y() * v - bend.z(), r = bend.w();
        double along = d, up = 0;
        if (d > 0) {
            const double a = std::min(d / r, double(turning.y())), rest = std::max(0., d - r * turning.y());
            along = r * std::sin(a) + rest * std::cos(a);
            up = r * (1 - std::cos(a)) + rest * std::sin(a);
        }
        const double x = 1 + bend.x() * (along - d), y = v + bend.y() * (along - d), c = std::cos(turning.x()), s = std::sin(turning.x());
        const double z = std::max(0., x * s + up * c);
        const double seen = tall / 2 + (y - tall / 2) * turning.z() / (turning.z() - z);
        return {number("spine") + (x * c - up * s) * number("way") * number("pageWidth"), seen * number("pageWidth")};
    }
};

} // namespace

class BookiroTests : public QObject {
    Q_OBJECT

private slots:
private:
    QTemporaryDir settingsDirectory;
private slots:
    void initTestCase() {
        QSettings::setPath(QSettings::NativeFormat,QSettings::UserScope,settingsDirectory.path());
        QQuickStyle::setStyle("Material");
        registerPlayback();
        qputenv("XDG_CACHE_HOME", settingsDirectory.filePath("cache").toUtf8());
        qputenv("QML_DISK_CACHE_PATH", settingsDirectory.filePath("qml").toUtf8());
    }
    // Most tests are of the scrolling reader. Those of the book ask for it.
    void init() { Backend().save("bookMode", 0); }

    // Qt keeps a compiled copy of any QML it had to parse at run time. Bookiro's
    // own is compiled into the program, so there is nothing to keep.
    void theInterfaceIsCompiledIn() {
        Stage stage;
        QVERIFY(stage.window);
        QCOMPARE(QDir(settingsDirectory.filePath("qml")).entryList(QDir::Files), QStringList());
    }

    // The speed and sleep menus are made on the first click. They must open in
    // the same place then as later, and take a choice and Escape.
    // The marketplace review asked for no compiled shader in the repository: each one the interface
    // names is built from its source, and none is checked in next to it.
    void theShadersAreBuiltFromSource() {
        const QDir sources(QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath());
        QCOMPARE(QDir(sources.filePath("shaders")).entryList({"*.qsb"}), QStringList());
        static const QRegularExpression named("qrc:(/Bookiro/shaders/([^\"]+)\\.qsb)");
        int found = 0;
        for (const QString &name : sources.entryList({"*.qml"})) {
            QFile file(sources.filePath(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(file.readAll());
            for (auto it = named.globalMatch(text); it.hasNext(); ++found) {
                const auto match = it.next();
                QVERIFY2(QFile::exists(":" + match.captured(1)), qPrintable(match.captured(1)));
                QVERIFY2(sources.exists("shaders/" + match.captured(2)), qPrintable(match.captured(2)));
            }
        }
        QVERIFY(found >= 6);
    }

    void playerMenusOpenOnTheFirstClick() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.window->setProperty("track", QVariantMap{{"key", "/tape"}, {"title", "Tape"}, {"author", ""}, {"kind", 1}}));
        for (const QSize size : {QSize(1300, 800), QSize(480, 674)}) {
            app.window->resize(size);
            QTRY_COMPARE(app.window->size(), size);
            for (const char *name : {"speed", "sleep"}) {
                QQuickItem *button = nullptr;
                QTRY_VERIFY([&] {
                    for (auto *each : items(app.window->contentItem(), name))
                        if (each->isVisible() && each->mapToScene({each->width(), 0}).x() <= size.width())
                            button = each;
                    return button != nullptr;
                }());
                QPointF place;
                for (int turn = 0; turn < 2; ++turn) {
                    QTest::mouseClick(app.window, Qt::LeftButton, {}, button->mapToScene({button->width() / 2, button->height() / 2}).toPoint());
                    auto *menu = button->property("menu").value<QObject *>();
                    QVERIFY(menu);
                    QTRY_VERIFY(menu->property("opened").toBool());
                    auto *panel = menu->property("contentItem").value<QQuickItem *>();
                    QVERIFY(panel && panel->height() > 100);
                    if (turn)
                        QCOMPARE(panel->mapToScene({}), place);
                    place = panel->mapToScene({});
                    QVERIFY2(place.y() + panel->height() <= button->mapToScene({}).y() + 1, name);
                    QTest::keyClick(app.window, Qt::Key_Escape);
                    QTRY_VERIFY(!menu->property("visible").toBool());
                }
            }
        }
        QCOMPARE(app.warnings, QStringList());
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    // A line that never ends is not kept. The connection is made anew.
    void themeDropsAnEndlessEvent() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        auto *endless = events.nextPendingConnection();
        endless->write(QByteArray(3 * 1024 * 1024, 'x'));
        QTRY_COMPARE(endless->state(), QLocalSocket::UnconnectedState);
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 4);
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":9}"));
        events.nextPendingConnection()->write("configreloaded>>\n");
        QTRY_COMPARE(theme.radius(), 9);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void failedWorkersAreReportedOnceAndLeaveNothing() {
        FakeWorker worker("if job['src'] == 'crash': os.kill(os.getpid(), signal.SIGKILL)\n"
                          "if job['src'] == 'exit': sys.exit(3)\n"
                          "if job['src'] == 'noise': print('not json')\n");
        Backend backend;
        QSignalSpy failed(&backend, &Backend::failed);
        int expected = 0;
        for (const QString src : {"crash", "exit", "noise"}) {
            backend.run("read", src);
            ++expected;
            QTRY_COMPARE(failed.size(), expected);
            QTRY_VERIFY(backend.findChildren<QProcess *>().isEmpty());
            QCOMPARE(failed.size(), expected);
        }
        // Without Python there is a message too, and a transfer can be started again.
        const auto path = qgetenv("PATH");
        qputenv("PATH", "/nonexistent");
        QSignalSpy ended(&backend, &Backend::transferEnded);
        backend.run("torrent", "one");
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(failed.size(), ++expected);
        qputenv("PATH", path);
        backend.run("torrent", "exit");
        QTRY_COMPARE(ended.size(), 2);
        QCOMPARE(failed.size(), ++expected);
    }

    void stoppedWorkersTakeTheirToolsAlong() {
        // A worker waits for tools like ebook-convert and curl, and cleans up
        // its temporary files when interrupted.
        FakeWorker worker("name = here + '/' + job['src']\n"
                          "try:\n"
                          "    tool = subprocess.Popen(['sleep', '60'])\n"
                          "    open(name, 'w').write(f'{tool.pid}\\n')\n"
                          "    tool.wait()\n"
                          "finally:\n"
                          "    open(name + '.cleaned', 'w').close()\n");
        const auto tool = [&](const char *name) { return pidIn(worker.dir.filePath(name)); };
        {
            Backend backend;
            QSignalSpy failed(&backend, &Backend::failed);
            backend.run("read", "first");
            QTRY_VERIFY(alive(tool("first")));
            backend.run("read", "second");
            QTRY_VERIFY(!alive(tool("first")));
            QTRY_VERIFY(QFile::exists(worker.dir.filePath("first.cleaned")));
            backend.run("torrent", "third");
            QTRY_VERIFY(alive(tool("third")));
            backend.stopTransfer();
            QTRY_VERIFY(!alive(tool("third")));
            QTRY_VERIFY(alive(tool("second")));
            QVERIFY(failed.isEmpty());
        }
        // Leaving the app stops the rest.
        QTRY_VERIFY(!alive(tool("second")));
        QVERIFY(QFile::exists(worker.dir.filePath("second.cleaned")));
    }

    void aStubbornWorkerIsKilled() {
        FakeWorker worker("signal.signal(signal.SIGINT, signal.SIG_IGN)\n"
                          "open(here + '/' + job['src'], 'w').write(f'{os.getpid()}\\n')\n"
                          "time.sleep(60)\n");
        const auto pid = [&](const char *name) { return pidIn(worker.dir.filePath(name)); };
        QElapsedTimer leaving;
        {
            Backend backend;
            backend.run("read", "first");
            QTRY_VERIFY(alive(pid("first")));
            backend.run("read", "second");
            QTRY_VERIFY(alive(pid("second")));
            QTRY_VERIFY(!alive(pid("first")));
            leaving.start();
        }
        QVERIFY(!alive(pid("second")));
        QVERIFY(leaving.elapsed() < 4000);
    }

    void manyImportsRunAFewAtATime() {
        FakeWorker worker("mark = f\"{here}/{os.getpid()}.running\"\n"
                          "open(mark, 'w').close()\n"
                          "time.sleep(.1)\n"
                          "print(json.dumps(dict(rows=[dict(key=job['src'], kind=0,\n"
                          "    title=str(len([n for n in os.listdir(here) if n.endswith('.running')])))])), flush=True)\n"
                          "os.unlink(mark)\n");
        Backend backend;
        const auto before = backend.library().size();
        for (int i = 0; i < 40; ++i)
            backend.run("scan", QString("/many/%1.txt").arg(i));
        QTRY_COMPARE_WITH_TIMEOUT(backend.library().size(), before + 40, 20000);
        for (int i = 0; i < 40; ++i) {
            const auto row = backend.library().value(i).toMap();
            QVERIFY(row["key"].toString().startsWith("/many/"));
            QVERIFY2(row["title"].toInt() <= 4, qPrintable(row["title"].toString() + " at once"));
        }
        for (int i = 0; i < 40; ++i)
            backend.remove(QString("/many/%1.txt").arg(i));
        // One that fails to start gives its place to the next.
        const auto path = qgetenv("PATH");
        qputenv("PATH", "/nonexistent");
        QSignalSpy failed(&backend, &Backend::failed);
        for (int i = 0; i < 6; ++i)
            backend.run("scan", "/none");
        QTRY_COMPARE(failed.size(), 6);
        qputenv("PATH", path);
        QTRY_VERIFY(backend.findChildren<QProcess *>().isEmpty());
    }

    void oddFilenamesReachTheLibrary() {
        QTemporaryDir dir;
        Backend backend;
        for (const QString name : {"æøå % 100%25 #1?.txt", "two\nlines.txt", "-dash 'n' \"quotes\";$(x).txt", "é日本🎧.txt"}) {
            const auto path = dir.filePath(name);
            QVERIFY(write(path, "Hello"));
            QCOMPARE(backend.path(backend.local(path)), path);
            backend.OpenFiles({"--compact", path});
            QTRY_COMPARE_WITH_TIMEOUT(backend.library().value(0).toMap()["key"].toString(), path, 5000);
            backend.save("page" + path, 7);
            QCOMPARE(backend.get("page" + path, 0).toInt(), 7);
            backend.remove(path);
        }
    }

    void settingsOfEarlierVersionsAndLargeLibrariesLast() {
        // What 0.3.0 and 0.3.1 wrote: the library as JSON, everything else as
        // state/<hex of the name>.
        const QString key = "/books/Ærlig 100%.epub";
        const auto hex = [](const QString &name) { return "state/" + QString::fromLatin1(name.toUtf8().toHex()); };
        QVariant kept;
        {
            QSettings old("Bookiro", "Bookiro");
            kept = old.value("library");
            QJsonArray rows{QJsonObject{{"key", key}, {"title", "Ærlig"}, {"kind", 0}}};
            for (int i = 1; i < 2000; ++i)
                rows.append(QJsonObject{{"key", QString("/books/%1.epub").arg(i)}, {"title", "Book"}, {"kind", 0}});
            old.setValue("library", QJsonDocument(rows).toJson(QJsonDocument::Compact));
            old.setValue(hex("page" + key), 12);
            old.setValue(hex("offset" + key), .25);
            old.setValue(hex("marks" + key), "[{\"page\":3,\"label\":\"@★, \\\"x\\\"\"}]");
            old.setValue(hex("font"), 26);
            for (int i = 1; i < 2000; ++i)
                for (const char *name : {"page", "offset", "progress", "pos", "marks"})
                    old.setValue(hex(name + QString("/books/%1.epub").arg(i)), QString(200, 'x'));
        }
        {
            Backend backend;
            QCOMPARE(backend.library().size(), 2000);
            QCOMPARE(backend.library().first().toMap()["title"].toString(), QString("Ærlig"));
            QCOMPARE(backend.get("page" + key, 0).toInt(), 12);
            QCOMPARE(backend.get("offset" + key, 0).toDouble(), .25);
            QCOMPARE(backend.get("marks" + key, "").toString(), QString("[{\"page\":3,\"label\":\"@★, \\\"x\\\"\"}]"));
            QCOMPARE(backend.get("font", 22).toInt(), 26);
            backend.save("page" + key, 13);
            QElapsedTimer writing;
            writing.start();
            backend.flush();
            qInfo() << "Saved 2000 items and 10000 states in" << writing.elapsed() << "ms";
            // Another process sees it at once, as after a crash here.
            QSettings reread(QSettings("Bookiro", "Bookiro").fileName(), QSettings::IniFormat);
            QCOMPARE(reread.value(hex("page" + key)).toInt(), 13);
        }
        QSettings settings("Bookiro", "Bookiro");
        settings.remove("state");
        settings.setValue("library", kept);
    }

    void desktopControlsFollowThePlayer() {
        QQmlApplicationEngine engine;
        engine.loadData(R"QML(import QtQuick
Window {
    property string playState: "Stopped"
    property string mediaTitle
    property real mediaPosition
    property real mediaDuration
    property var player: QtObject { property real playbackRate: 1.5 }
    function playPause() { playState = playState === "Playing" ? "Paused" : "Playing" }
    function seekTo(ms) { mediaPosition = ms }
})QML");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        MediaRoot root(window);
        Media media(window);
        // What the specification requires of every player.
        for (const char *name : {"SupportedUriSchemes", "SupportedMimeTypes"})
            QVERIFY2(root.property(name).isValid(), name);
        for (const char *name : {"Rate", "MinimumRate", "MaximumRate", "Volume"})
            QVERIFY2(media.property(name).isValid(), name);
        QVERIFY(media.metaObject()->indexOfSignal("Seeked(qlonglong)") >= 0);
        QCOMPARE(media.property("Rate").toDouble(), 1.5);
        QVERIFY(!media.property("CanPlay").toBool());

        window->setProperty("mediaTitle", "Book");
        QVERIFY(media.property("CanPlay").toBool());
        // A stream without a length can't be sought in.
        QVERIFY(!media.property("CanSeek").toBool());
        window->setProperty("mediaPosition", 5000);
        media.Seek(15000000);
        QCOMPARE(media.position(), 5000000);
        window->setProperty("mediaDuration", 60000);
        QVERIFY(media.property("CanSeek").toBool());
        QCOMPARE(media.property("Metadata").toMap()["mpris:length"].toLongLong(), 60000000);

        QSignalSpy seeked(&media, SIGNAL(Seeked(qlonglong)));
        const QDBusObjectPath track("/bookiro/current");
        media.SetPosition(track, 20000000);
        QCOMPARE(media.position(), 20000000);
        QCOMPARE(seeked.size(), 1);
        QCOMPARE(seeked.last().first().toLongLong(), 20000000);
        // Positions outside the track are ignored; playing on is no seek.
        media.SetPosition(track, 61000000);
        media.SetPosition(track, -1);
        media.SetPosition(QDBusObjectPath("/other"), 1000000);
        QCOMPARE(media.position(), 20000000);
        media.Play();
        QCOMPARE(media.status(), QString("Playing"));
        window->setProperty("mediaPosition", 20100);
        QCOMPARE(seeked.size(), 1);
        media.Seek(-30000000);
        QCOMPARE(media.position(), 0);
        QCOMPARE(seeked.size(), 2);
    }

    void syncMovesBetweenDevices() {
        // A phone's file, written as Readium would name the place, reaches the
        // open book, and what is done here reaches the shared folder.
        QTemporaryDir dir;
        const auto path = dir.filePath("Book.epub");
        QProcess zip;
        zip.start("python3", {"-c", R"PY(
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'w') as z:
    z.writestr('META-INF/container.xml', '<container><rootfile full-path="OEBPS/b.opf"/></container>')
    z.writestr('OEBPS/b.opf', '<package><item id="a" href="one.xhtml"/><item id="b" href="to%20.xhtml"/><itemref idref="a"/><itemref idref="b"/></package>')
    z.writestr('OEBPS/one.xhtml', ''.join(f'<p>First   chapter\n     line {i} goes on for a while here.</p>' for i in range(300)))
    z.writestr('OEBPS/to .xhtml', ''.join(f'<p>Second chapter line {i} goes on for a while here.</p>' for i in range(300)))
)PY", path});
        QVERIFY(zip.waitForFinished(10000));
        QCOMPARE(zip.exitCode(), 0);
        const auto shared = dir.filePath("shared");
        QVERIFY(QDir().mkpath(shared));

        Translator translator(dir.path() + "/language");
        Theme theme(dir.path());
        Backend backend;
        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors) warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Bookiro/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto *reader = item(window->contentItem(), "readerText");
        auto *view = item(window->contentItem(), "viewport");
        backend.run("scan", path);
        QTRY_VERIFY_WITH_TIMEOUT(reader->property("length").toInt() > 0, 5000);
        QTest::qWait(150);

        auto json = [](const QVariant &value) { return QJsonDocument::fromJson(value.toString().toUtf8()); };
        // Opening a book is not a move.
        QVERIFY(QMetaObject::invokeMethod(window, "remember"));
        QVERIFY(backend.get("pos" + path, "").toString().isEmpty());
        QTest::keyClick(window, Qt::Key_Right);
        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QVERIFY(QMetaObject::invokeMethod(window, "remember"));
        const auto moved = json(backend.get("pos" + path, "")).object();
        QVERIFY(moved["updated"].toDouble() > 1);
        QCOMPARE(moved["locator"].toObject()["href"].toString(), QString("OEBPS/one.xhtml"));

        QVERIFY(QMetaObject::invokeMethod(window, "shareWith", Q_ARG(QVariant, shared)));
        auto exported = [&] { return QDir(shared).entryList({"bookiro-sync-*.json"}, QDir::Files); };
        QTRY_COMPARE_WITH_TIMEOUT(exported().size(), 1, 5000);
        QTRY_VERIFY(!window->property("syncStatus").toString().isEmpty());
        QFile own(shared + "/" + exported().first());
        QVERIFY(own.open(QIODevice::ReadOnly));
        const auto items = QJsonDocument::fromJson(own.readAll()).object()["items"].toObject();
        QCOMPARE(items.size(), 1);
        const auto id = items.keys().first();
        const auto mine = items[id].toObject()["marks"].toObject();
        QCOMPARE(mine.size(), 1);

        const double later = QDateTime::currentMSecsSinceEpoch() + 5000;
        const QJsonObject place{{"href", "OEBPS/to%20.xhtml"}, {"type", "application/xhtml+xml"},
            {"locations", QJsonObject{{"progression", 0.5}, {"totalProgression", 0.75}}}};
        QJsonObject quote = place;
        quote["text"] = QJsonObject{{"highlight", "chapter line\n 151 goes"}};
        const QJsonObject phone{{"format", "bookiro.sync"}, {"version", 1}, {"device", "phone123"},
            {"items", QJsonObject{{id, QJsonObject{
                {"position", QJsonObject{{"updated", later}, {"locator", place}}},
                {"marks", QJsonObject{
                    {"phone-1", QJsonObject{{"updated", later}, {"kind", "highlight"}, {"label", "151"}, {"locator", quote}}},
                    {mine.keys().first(), QJsonObject{{"updated", later}, {"deleted", true}}}}}}}}}};
        QVERIFY(write(shared + "/bookiro-sync-phone123.json", QJsonDocument(phone).toJson()));
        QVERIFY(QMetaObject::invokeMethod(window, "syncNow", Q_ARG(QVariant, false)));
        QTRY_VERIFY_WITH_TIMEOUT(window->property("page").toInt() >= 2, 5000);
        QTest::qWait(150);
        int offset = 0;
        QVERIFY(QMetaObject::invokeMethod(reader, "positionAt", Q_RETURN_ARG(int, offset), Q_ARG(double, 1.0),
                                          Q_ARG(double, view->property("contentY").toDouble())));
        QString shown;
        QVERIFY(QMetaObject::invokeMethod(reader, "getText", Q_RETURN_ARG(QString, shown), Q_ARG(int, offset), Q_ARG(int, offset + 400)));
        QVERIFY2(shown.contains("Second chapter line 15") || shown.contains("Second chapter line 14"), qPrintable(shown));

        const auto marks = json(backend.get("marks" + path, "")).array();
        QCOMPARE(marks.size(), 1);
        const auto mark = marks.first().toObject();
        QCOMPARE(mark["id"].toString(), QString("phone-1"));
        QVERIFY(mark["page"].toInt() >= 2);
        if (mark["page"].toInt() == window->property("page").toInt()) {
            QVERIFY(QMetaObject::invokeMethod(reader, "getText", Q_RETURN_ARG(QString, shown),
                                              Q_ARG(int, mark["start"].toInt()), Q_ARG(int, mark["end"].toInt())));
            QCOMPARE(shown, QString("chapter line 151 goes"));
        }
        // Arriving is not a move either.
        QVERIFY(QMetaObject::invokeMethod(window, "remember"));
        QCOMPARE(json(backend.get("pos" + path, "")).object()["updated"].toDouble(), later);
        // The phone's clock runs ahead. What is done here now still counts as newer.
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_VERIFY(QMetaObject::invokeMethod(window, "remember")
                    && json(backend.get("pos" + path, "")).object()["updated"].toDouble() > later);
        QVERIFY(QMetaObject::invokeMethod(window, "dropMark", Q_ARG(QVariant, 0)));
        QVERIFY(json(backend.get("gone" + path, "")).object()["phone-1"].toDouble() > later);
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(QMetaObject::invokeMethod(window, "shareWith", Q_ARG(QVariant, QString())));
        backend.remove(path);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void lastPositionLeavesBeforeTheAppDoes() {
        QTemporaryDir dir;
        const auto path = dir.filePath("Tape.mp3");
        QVERIFY(write(path, "sound"));
        {
            Backend backend;
            const QJsonObject row{{"key", path}, {"kind", 1},
                {"position", QJsonObject{{"updated", 1000}, {"ms", 4321}, {"finished", false}}}};
            backend.run("sync", QJsonDocument(QJsonObject{{"folder", dir.path()}, {"device", "leaving1"},
                {"rows", QJsonArray{row}}}).toJson());
        }
        QFile file(dir.filePath("bookiro-sync-leaving1.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().contains("4321"));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend;

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Bookiro/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *welcome = window->findChild<QObject *>("welcome");
        QVERIFY(welcome);
        QVERIFY(QMetaObject::invokeMethod(welcome, "open"));
        QTRY_VERIFY(welcome->property("visible").toBool());
        QVERIFY(window->setProperty("desktopColors", true));
        QCOMPARE(window->color(), theme.background());
        QCOMPARE(window->property("lime").value<QColor>(), theme.accent());
        QCOMPARE(backend.get("desktopColors", 0).toInt(), 1);
        QVERIFY(window->setProperty("desktopColors", false));
        QCOMPARE(window->color(), QColor("#0c0c0c"));
        QVERIFY(QMetaObject::invokeMethod(welcome, "close"));
        QTRY_COMPARE(backend.get("welcomeSeen", 0).toInt(), 1);
        QVERIFY(item(window->contentItem(), "search"));
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(item(window->contentItem(), "search")->hasActiveFocus());
        QTemporaryDir library;
        const auto path = library.filePath("Test.txt");
        QVERIFY(write(path, "Bookiro <img src=\"https://example.org\">\n" + QByteArray(14000, 'A')));
        backend.run("scan", path);
        auto *reader = item(window->contentItem(), "readerText");
        QVERIFY(reader);
        QTRY_VERIFY_WITH_TIMEOUT(reader->property("text").toString().contains("Bookiro"), 5000);
        QVERIFY(!reader->property("text").toString().contains("<img"));
        auto *view = item(window->contentItem(), "viewport");
        QVERIFY(view);
        auto top = [&]() { return view->property("contentY").toDouble(); };
        auto bottom = [&]() { return view->property("contentHeight").toDouble()-view->height(); };
        QTRY_VERIFY(bottom()>view->height());
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(window->property("page").toInt(),0);
        QVERIFY(top()>0 && top()<=view->height());
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_VERIFY(top()<1);
        QTest::keyClick(window, Qt::Key_Right);
        const double first = top();
        auto *panel = window->findChild<QQuickWindow *>("pocket");
        QVERIFY(panel);
        QTest::keyClick(window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible() && !window->isVisible());
        QTRY_VERIFY(reader->window()==panel);
        QTest::qWait(120);
        QVERIFY(top()>0);
        panel->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(panel->isActive(),1000);
        // A layer loses keyboard focus when another client or popup takes it.
        QQuickWindow other;
        other.show();
        other.requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(!panel->isActive(), 1000);
        QTest::qWait(350);
        QVERIFY(panel->isVisible() && !window->isVisible());
        QVERIFY(reader->window() == panel);
        QVERIFY(QMetaObject::invokeMethod(window, "raiseCurrent"));
        QVERIFY(panel->isVisible() && !window->isVisible());
        other.hide();
        panel->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(panel->isActive(),1000);
        QTest::keyClick(panel, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!panel->isVisible() && window->isVisible(),1000);
        QTest::qWait(120);
        QVERIFY(qAbs(top()-first)<100);
        for(int i=0;i<100 && bottom()-top()>1;++i){
            const double before = top();
            QTest::keyClick(window,Qt::Key_Right);
            QCOMPARE(window->property("page").toInt(),0);
            QVERIFY(top()>before && top()-before<=view->height()+1);
        }
        QVERIFY(bottom()-top()<=1);
        QTest::keyClick(window,Qt::Key_Right);
        QCOMPARE(window->property("page").toInt(),1);
        QTest::keyClick(window,Qt::Key_Left);
        QTRY_VERIFY(window->property("page").toInt()==0 && bottom()-top()<=1);
        QTest::keyClick(window,Qt::Key_Right);

        QTRY_COMPARE_WITH_TIMEOUT(window->property("page").toInt(), 1, 1500);
        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QTRY_VERIFY(backend.get("marks" + path, "").toString().contains("Bookmark"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(backend.get("page" + path, -1).toInt(), 1);
        backend.run("scan", path);
        QTRY_COMPARE_WITH_TIMEOUT(window->property("page").toInt(), 1, 1500);
        QCOMPARE(backend.library().size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(reader->property("length").toInt()>0, 2000);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(reader->property("length").toInt(),0);

        // Optional private smoke inputs. Never write feed URLs or paths to the repo.
        if (const auto folder = qEnvironmentVariable("BOOKIRO_TEST_MEDIA"); !folder.isEmpty()) {
            QDir media(folder);
            for (const auto &name : media.entryList({"*.epub"},QDir::Files)) {
                QElapsedTimer watch;
                watch.start();
                backend.run("scan",media.absoluteFilePath(name));
                QTRY_VERIFY_WITH_TIMEOUT(reader->property("length").toInt()>0,10000);
                qInfo() << "EPUB first text displayed (ms)" << watch.elapsed();
                QCOMPARE(window->property("page").toInt(),0);
                for (int tick=0;tick<90 && window->property("page").toInt()==0;++tick)
                    QTest::keyClick(window,Qt::Key_Right);
                QTRY_COMPARE(window->property("page").toInt(),1);
                QTRY_VERIFY(reader->property("length").toInt()>0);
                QTest::keyClick(window,Qt::Key_Escape);
            }
            QVERIFY(window->setProperty("muteForTest",true));
            for (const auto &name : media.entryList({"*.mp3"},QDir::Files)) {
                backend.run("scan",media.absoluteFilePath(name));
                QTRY_COMPARE_WITH_TIMEOUT(window->property("mediaTitle").toString(),QFileInfo(name).completeBaseName(),5000);
                QTRY_VERIFY_WITH_TIMEOUT(window->property("mediaPosition").toInt()>200,5000);
                QTRY_VERIFY(window->property("mediaDuration").toInt()>0);
                auto *playerDialog=window->findChild<QObject *>("nowPlaying");
                QVERIFY(playerDialog);
                if (!playerDialog->property("visible").toBool())
                    QTest::keyClick(window,Qt::Key_P,Qt::ControlModifier);
                QTRY_VERIFY(playerDialog->property("visible").toBool());
                QTest::keyClick(window,Qt::Key_Escape);
                QTRY_VERIFY(!playerDialog->property("visible").toBool());
                QTest::keyClick(window,Qt::Key_Space,Qt::ControlModifier);
                QTRY_COMPARE(window->property("playState").toString(),QString("Paused"));
                qInfo() << "Muted playback passed (ms)" << window->property("mediaDuration").toInt();
            }
        }
        if (const auto input = qEnvironmentVariable("BOOKIRO_TEST_FEED_FILE"); !input.isEmpty()) {
            QFile feed(input);
            QVERIFY(feed.open(QIODevice::ReadOnly));
            const auto url = QString::fromUtf8(feed.readAll().trimmed());
            const auto before = backend.library().size();
            QSignalSpy results(&backend,&Backend::changed);
            for (int i = 1; i <= 2; ++i) {
                backend.run("feed",url);
                QTRY_COMPARE_WITH_TIMEOUT(results.size(), i, 25000);
                if (i == 1) {
                    QVERIFY(backend.library().size()>before);
                    qInfo() << "Imported episodes" << backend.library().size()-before;
                }
                QCOMPARE(window->property("tab").toInt(),2);
            }
            QSet<QString> keys;
            for(const auto &row : backend.library())keys.insert(row.toMap()["key"].toString());
            QCOMPARE(keys.size(),backend.library().size());
            Backend reopened;
            QCOMPARE(reopened.library().size(),backend.library().size());
        }
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void layoutFollowsTheWindow() {
        // Sidebar, rail or bottom bar by width, a shelf the arrows walk, and
        // a table of contents beside the page.
        QTemporaryDir dir;
        QProcess zip;
        zip.start("python3", {"-c", R"PY(
import sys, zipfile
for name in ('Alpha', 'Beta'):
    with zipfile.ZipFile(f'{sys.argv[1]}/{name}.epub', 'w') as z:
        z.writestr('META-INF/container.xml', '<container><rootfile full-path="b.opf"/></container>')
        z.writestr('b.opf', '<package><item id="a" href="one.xhtml"/><item id="b" href="two.xhtml"/><itemref idref="a"/><itemref idref="b"/></package>')
        for part in ('one', 'two'):
            z.writestr(part + '.xhtml', ''.join(f'<p>Chapter {part} line {i} goes on for a while.</p>' for i in range(200)))
)PY", dir.path()});
        QVERIFY(zip.waitForFinished(10000));
        QCOMPARE(zip.exitCode(), 0);

        Translator translator(dir.path() + "/language");
        Theme theme(dir.path());
        Backend backend;
        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors) warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Bookiro/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        if (auto *welcome = window->findChild<QObject *>("welcome"); welcome->property("visible").toBool())
            QMetaObject::invokeMethod(welcome, "close");

        auto *sidebar = item(window->contentItem(), "sidebar");
        auto *bottom = item(window->contentItem(), "bottomBar");
        QVERIFY(sidebar && bottom);
        window->resize(1300, 800);
        QTRY_COMPARE(sidebar->width(), 232.0);
        QVERIFY(sidebar->isVisible() && !bottom->isVisible());
        window->resize(900, 700);
        QTRY_COMPARE(sidebar->width(), 88.0);
        window->resize(480, 674);
        QTRY_VERIFY(!sidebar->isVisible());
        QVERIFY(bottom->isVisible());
        window->resize(1300, 800);
        QTRY_VERIFY(sidebar->isVisible());

        const auto books = [&] {
            int n = 0;
            for (const auto &row : backend.library())
                n += row.toMap()["key"].toString().startsWith(dir.path());
            return n;
        };
        backend.run("scan", dir.path());
        QTRY_COMPARE_WITH_TIMEOUT(books(), 2, 5000);
        QTest::keyClick(window, Qt::Key_1, Qt::ControlModifier);
        auto *shelf = item(window->contentItem(), "shelf");
        QVERIFY(shelf);
        QTRY_VERIFY(shelf->isVisible());
        QVERIFY(QMetaObject::invokeMethod(shelf, "forceActiveFocus"));
        QVERIFY(shelf->setProperty("currentIndex", 0));
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(shelf->property("currentIndex").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        // Another job's failure is no reason to close the book being opened.
        emit backend.failed("A feed is away", "feed");
        auto *reader = item(window->contentItem(), "readerText");
        QTRY_VERIFY_WITH_TIMEOUT(reader->property("length").toInt() > 0, 5000);

        auto *side = item(window->contentItem(), "side");
        QVERIFY(side);
        const bool open = side->isVisible();
        QTest::keyClick(window, Qt::Key_T, Qt::ControlModifier);
        QTRY_COMPARE(side->isVisible(), !open);
        auto *type = window->findChild<QObject *>("typeMenu");
        QVERIFY(type);
        QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier);
        QTRY_VERIFY(type->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier);
        QTRY_VERIFY(!type->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(window->property("settingsOpen").toBool());
        QTest::qWait(100);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void keysReachWhatHasFocus() {
        // Single keys are shortcuts only while nothing else wants them.
        Stage app;
        QVERIFY(app.ready());
        QTest::keyClick(app.window, Qt::Key_Comma, Qt::ControlModifier);
        const QString wanted = "Follow Omarchy theme";
        const auto focused = [&] {
            auto *at = app.window->activeFocusItem();
            return at ? at->property("text").toString() : QString();
        };
        for (int i = 0; i < 40 && focused() != wanted; ++i)
            QTest::keyClick(app.window, Qt::Key_Tab);
        QCOMPARE(focused(), wanted);
        const bool before = app.window->property("desktopColors").toBool();
        QTest::keyClick(app.window, Qt::Key_Space);
        QCOMPARE(app.window->property("desktopColors").toBool(), !before);
        QTest::keyClick(app.window, Qt::Key_Return);
        QCOMPARE(app.window->property("desktopColors").toBool(), before);

        auto *search = app.find("search");
        auto *help = app.window->findChild<QObject *>("help");
        QVERIFY(search && help);
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        QTest::keyClick(app.window, Qt::Key_Slash);
        QTRY_VERIFY(search->hasActiveFocus());
        for (const char key : {'a', '/', '?', ' ', 'b'})
            QTest::keyClick(app.window, key);
        QCOMPARE(search->property("text").toString(), QString("a/? b"));
        QVERIFY(!help->property("visible").toBool());

        // Escape empties the field before it puts the panel away.
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        panel->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(panel));
        QVERIFY(QMetaObject::invokeMethod(search, "forceActiveFocus"));
        QTest::keyClick(panel, Qt::Key_X);
        QTest::keyClick(panel, Qt::Key_Escape);
        QVERIFY(panel->isVisible());
        QCOMPARE(search->property("text").toString(), QString());
        QTest::keyClick(panel, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(app.window->isVisible());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void placeHoldsWhenTheWindowChanges() {
        Stage app;
        QVERIFY(app.ready());
        const auto path = app.shelve("one", 1) + "/Book 0000.txt";
        app.backend.run("scan", path);
        auto *reader = app.find("readerText");
        auto *view = app.find("viewport");
        QTRY_VERIFY_WITH_TIMEOUT(reader->property("length").toInt() > 0, 5000);
        QTest::qWait(150);
        const auto top = [&] {
            int at = 0;
            QMetaObject::invokeMethod(reader, "positionAt", Q_RETURN_ARG(int, at), Q_ARG(double, 1.0),
                                      Q_ARG(double, view->property("contentY").toDouble() + 2));
            return at;
        };
        for (int i = 0; i < 3; ++i)
            QTest::keyClick(app.window, Qt::Key_Right);
        const int place = top();
        QVERIFY(place > 1000);
        // Narrower and wider in turn, as when tiles are rearranged.
        for (const QSize &size : {QSize(900, 700), QSize(480, 674), QSize(1024, 600), QSize(420, 500), QSize(1300, 800)}) {
            app.window->resize(size);
            QTest::qWait(150);
            QVERIFY2(qAbs(top() - place) < 130, qPrintable(QString("%1 px: %2, was %3").arg(size.width()).arg(top()).arg(place)));
        }
        QVERIFY2(qAbs(top() - place) < 5, qPrintable(QString("%1, was %2").arg(top()).arg(place)));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // A page is filled from the middle of a chapter, often of a sentence. Its
    // lines must break where they did when the chapter was divided, in every script.
    void pagesBreakLinesWhereTheyWereCounted_data() {
        QTest::addColumn<QString>("family");
        QTest::addColumn<int>("size");
        QTest::addColumn<double>("leading");
        QTest::addColumn<QSizeF>("paper");
        QTest::newRow("window") << "serif" << 22 << 1.45 << QSizeF(588, 640);
        QTest::newRow("panel") << "sans-serif" << 18 << 1.2 << QSizeF(331, 420);
        QTest::newRow("large type") << "serif" << 46 << 1.7 << QSizeF(413, 388);
        QTest::newRow("small type") << "monospace" << 14 << 1.2 << QSizeF(420, 700);
        QTest::newRow("tiny window") << "serif" << 30 << 1.45 << QSizeF(180, 120);
    }
    void pagesBreakLinesWhereTheyWereCounted() {
        QFETCH(QString, family);
        QFETCH(int, size);
        QFETCH(double, leading);
        QFETCH(QSizeF, paper);
        QTemporaryDir dir;
        QImage picture(400, 900, QImage::Format_RGB32);
        picture.fill(Qt::darkGreen);
        QVERIFY(picture.save(dir.filePath("tall.png")));
        QString text = "A heading\n\n";
        QVariantList styles{QVariantList{0, 0, 9, 1}};
        const QStringList samples{
            QString::fromUtf8("Isen sang under støvlene da hun gikk ut på fjorden, office affluent fjord – og «ingen» hadde vært her før. "),
            QString::fromUtf8("في البدء كانت الكلمة، وقال Bookiro 0.6 إن الصفحة 123 تنتهي هنا. ثم عاد إلى البيت. "),
            QString::fromUtf8("בראשית היה הדבר, and then some English (in brackets) בתוך המשפט הארוך הזה. "),
            QString::fromUtf8("春はあけぼの。やうやう白くなりゆく山ぎは、少し明かりて、紫だちたる雲の細くたなびきたる。"),
            QString::fromUtf8("Tiếng Việt có dấu, हिन्दी में लिखा हुआ, e\u0301a\u0308o\u0302 👩‍👩‍👧‍👦 👍🏽 🇳🇴 family. "),
            QString(260, 'W') + " "};
        for (int i = 0; i < 40; ++i) {
            QString paragraph;
            for (int n = 0; n < 1 + i * 7 % 12; ++n)
                paragraph += samples[i % samples.size()];
            styles << QVariant(QVariantList{0, text.size() + 5, text.size() + 40, 7 + i % 2});
            text += paragraph.trimmed() + "\n\n";
            if (i % 9 == 4) {
                styles << QVariant(QVariantList{0, text.size(), text.size() + 11, 2});
                text += "Under title\n\n";
            }
            if (i % 11 == 3)
                text += QString(QChar(0xe000)) + "\n\n* * *\n\n";
        }
        text += samples[0].repeated(120);
        // Cut like the worker does it, in the middle of sentences.
        QStringList parts;
        QVariantList files, moved;
        QVector<int> starts;
        for (int from = 0; from < text.size();) {
            int end = from + 6000 < text.size() ? int(text.lastIndexOf(' ', from + 6000)) : int(text.size());
            if (end <= from + 3500)
                end = std::min(from + 6000, int(text.size()));
            starts << from;
            parts << text.mid(from, end - from);
            files << 0;
            from = end < text.size() && text[end] == ' ' ? end + 1 : end;
        }
        for (const QVariant &row : std::as_const(styles)) {
            const auto span = row.toList();
            const int part = int(std::upper_bound(starts.begin(), starts.end(), span[1].toInt()) - starts.begin()) - 1;
            moved << QVariant(QVariantList{part, span[1].toInt() - starts[part], span[2].toInt() - starts[part], span[3]});
        }

        Paginator pages;
        pages.setBook(parts, files, moved, {QUrl::fromLocalFile(dir.filePath("tall.png")).toString()}, true);
        QFont font;
        font.setFamily(family);
        font.setPixelSize(size);
        pages.layout(font, leading, paper.width(), paper.height(), 1, 0);
        QTRY_VERIFY_WITH_TIMEOUT(pages.counted(), 20000);
        QVERIFY(pages.total() > 5);

        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nTextEdit { readOnly: true; textFormat: TextEdit.RichText; wrapMode: Text.Wrap }", {});
        std::unique_ptr<QObject> edit(component.create());
        QVERIFY2(edit, qPrintable(component.errorString()));
        edit->setProperty("width", paper.width());
        edit->setProperty("font", font);
        auto *shown = edit->property("textDocument").value<QQuickTextDocument *>();
        QVERIFY(shown);
        QVector<int> onPages;
        QString read;
        const int spaces = int(text.count(' '));
        for (int leaf = 0; leaf < pages.total(); ++leaf) {
            pages.show(shown, leaf);
            const auto *document = shown->textDocument();
            const qreal width = document->textWidth();
            QCOMPARE(width, paper.width());
            qreal bottom = 0;
            int lines = 0;
            for (auto block = document->begin(); block.isValid(); block = block.next())
                for (int i = 0; i < block.layout()->lineCount(); ++i, ++lines) {
                    const auto line = block.layout()->lineAt(i);
                    onPages << int(pages.rawAt(leaf, block.position() + line.textStart()));
                    bottom = block.layout()->position().y() + line.y() + line.height();
                }
            QVERIFY2(lines == 1 || bottom <= paper.height() + 1, qPrintable(QString("page %1 of %2 ends at %3").arg(leaf).arg(pages.total()).arg(bottom)));
            // Both ways, and never to another page.
            for (int at = int(pages.from(leaf)); at < int(pages.to(leaf)); at += 7) {
                QCOMPARE(int(pages.rawAt(leaf, pages.shownAt(leaf, at))), at);
                QCOMPARE(pages.leafAt(at), leaf);
            }
            if (leaf)
                QVERIFY(pages.from(leaf) >= pages.to(leaf - 1));
            read += document->toPlainText() + "\n";
        }
        // The same chapter in one piece breaks at the same letters.
        const QString joined = parts.join(QString());
        Paginator::Book whole;
        QVERIFY(spaces > 0);
        QVector<int> inOne;
        pages.layout(font, leading, paper.width(), 1e7, 1, 0);
        QTRY_COMPARE_WITH_TIMEOUT(pages.total(), 1, 20000);
        pages.show(shown, 0);
        for (auto block = shown->textDocument()->begin(); block.isValid(); block = block.next())
            for (int i = 0; i < block.layout()->lineCount(); ++i)
                if (!block.text().trimmed().isEmpty())
                    inOne << int(pages.rawAt(0, block.position() + block.layout()->lineAt(i).textStart()));
        const QSet<int> known(inOne.begin(), inOne.end());
        QVector<int> letters;
        for (int at : std::as_const(onPages))
            if (known.contains(at) || !joined.mid(at, 1).trimmed().isEmpty())
                letters << at;
        QCOMPARE(letters, inOne);
        const auto squash = [](QString s) { return s.remove(QRegularExpression("[\\s\ufffc\ue000]+")); };
        QCOMPARE(squash(read), squash(text));
    }

    void pagesKeepWhatBelongsTogether() {
        // Three-line paragraphs and headings against every foot of the page.
        QString text;
        QVariantList styles;
        for (int i = 0; i < 160; ++i) {
            if (i % 5 == 0) {
                styles << QVariant(QVariantList{0, text.size(), text.size() + 7, 2});
                text += "Heading\n\n";
            }
            text += QString("word%1 ").arg(i).repeated(3 + i * 5 % 37).trimmed() + "\n\n";
        }
        text = text.trimmed();
        Paginator pages;
        pages.setBook({text}, {0}, styles, {}, true);
        QFont font("serif");
        font.setPixelSize(20);
        for (int height = 300; height < 420; height += 13) {
            pages.layout(font, 1.45, 400, height, 1, 0);
            QTRY_VERIFY_WITH_TIMEOUT(pages.counted(), 5000);
            for (int leaf = 0; leaf < pages.total() - 1; ++leaf) {
                const QString shown = text.mid(int(pages.from(leaf)), int(pages.to(leaf) - pages.from(leaf)));
                QVERIFY2(!shown.trimmed().endsWith("Heading"), "a heading is left at the foot");
                // How much of the paragraph is on either side of a break inside it.
                const int at = int(pages.from(leaf + 1));
                if (at > 0 && text[at - 1] != '\n') {
                    QTextDocument document;
                    const qsizetype from = text.lastIndexOf('\n', at - 1) + 1, to = text.indexOf('\n', at);
                    Paginator::Book one;
                    one.text = text;
                    one.parts = one.chapters = {0, text.size()};
                    one.prose = true;
                    for (const QVariant &row : std::as_const(styles))
                        one.spans << Paginator::Span{row.toList()[1].toInt(), row.toList()[2].toInt(), 2};
                    document.setUseDesignMetrics(true);
                    Paginator::fill(document, one, {font, 1.45, 400, double(height)}, from, to < 0 ? text.size() : to);
                    document.setTextWidth(400);
                    document.documentLayout()->documentSize();
                    const auto *layout = document.begin().layout();
                    int line = 0;
                    while (line < layout->lineCount() && layout->lineAt(line).textStart() + from < at)
                        ++line;
                    QVERIFY2(line >= 2 && layout->lineCount() - line >= 2,
                             qPrintable(QString("line %1 of %2 begins page %3").arg(line).arg(layout->lineCount()).arg(leaf + 1)));
                }
            }
        }
    }

    // A look inside a finished book leaves it finished. Reading on from an earlier
    // place doesn't.
    void finishedBooksStayFinished_data() {
        QTest::addColumn<int>("mode");
        QTest::newRow("scroll") << 0;
        QTest::newRow("book") << 1;
    }
    void finishedBooksStayFinished() {
        QFETCH(int, mode);
        Stage app;
        QVERIFY(app.ready());
        const QString path = app.novel(QString("Finished %1").arg(mode), 200);
        QVERIFY(app.openNovel(path));
        app.backend.save("bookMode", mode);
        app.window->setProperty("bookMode", mode);
        QTest::qWait(300);
        const auto row = app.window->property("book");
        const QString name = "progress" + path;
        const auto progress = [&] { return app.backend.get(name, "").toString(); };
        const auto key = [&](Qt::Key k) { QTest::keyClick(app.window, k); QTest::qWait(150); };
        const auto leave = [&] {
            QMetaObject::invokeMethod(app.window, "back");
            QTRY_VERIFY(app.window->property("book").isNull() || !app.window->property("book").isValid());
        };
        const auto open = [&] {
            QMetaObject::invokeMethod(app.window, "openFrom", Q_ARG(QVariant, row), Q_ARG(QVariant, false));
            QTest::qWait(500);
        };
        key(Qt::Key_Right);
        leave();
        QVERIFY(progress().endsWith('%'));
        QVERIFY(progress() != "100%");

        app.backend.save(name, "✓");
        open();
        QMetaObject::invokeMethod(app.window, "remember");
        QCOMPARE(progress(), QString("✓"));
        app.window->resize(1000, 720);
        QTest::qWait(300);
        key(Qt::Key_Left);
        leave();
        QCOMPARE(progress(), QString("✓"));

        open();
        key(Qt::Key_Right);
        leave();
        QVERIFY(progress().endsWith('%'));
        QVERIFY(progress() != "100%");
        QCOMPARE(app.warnings, QStringList());
    }

    // Every page to the end and back, in both views, has what the book says and
    // nothing twice. The contents lead to their headings, and a book that is
    // closed opens where it was. BOOKIRO_SAMPLES names a folder of real books.
    void everyPageOfABookIsRead_data() {
        QTest::addColumn<QString>("sample");
        QTest::newRow("made for this") << QString();
        const QDir samples(qEnvironmentVariable("BOOKIRO_SAMPLES", "/nowhere"));
        for (const QString &name : samples.entryList({"*.epub", "*.fb2", "*.txt", "*.html", "*.md"}, QDir::Files))
            QTest::newRow(qPrintable(name)) << samples.filePath(name);
    }
    void everyPageOfABookIsRead() {
        QFETCH(QString, sample);
        Stage app;
        QVERIFY(app.ready());
        const auto squash = [](QString text) {
            return text.removeIf([](QChar c) { return c.isSpace() || c == u'\xfffc' || c == u'\x200b' || (c >= u'\xe000' && c <= u'\xe1ff'); });
        };
        const auto plain = [](QString text) { return text.toLower().remove(QRegularExpression("[^\\p{L}\\p{N}]+", QRegularExpression::UseUnicodePropertiesOption)); };
        if (sample.isEmpty()) {
            QString html = "<h1>Tale</h1><p>First comes The well, and then The gate.</p><table><tr><td>I.</td><td>The well</td></tr></table>";
            for (const char *title : {"The well", "The gate", "The well again"}) {
                html += QString("<h2>%1</h2>").arg(title);
                for (int i = 0; i < 90; ++i)
                    html += QString("<p>%1 &lt;%2&gt; <i>søt</i> 😀 &amp; <b>%3</b></p>").arg(QString("word ").repeated(i % 60)).arg(i).arg(QString("x").repeated(i * 3));
            }
            sample = app.dir.filePath("made.html");
            write(sample, html.toUtf8());
        }
        app.backend.save("bookMode", 1);
        app.window->setProperty("bookMode", 1);
        app.backend.run("scan", sample);
        QTRY_VERIFY_WITH_TIMEOUT(app.find("book") && app.find("book")->property("counted").toBool(), 60000);
        auto *book = app.find("book");
        const auto known = [&](const char *name) {
            const auto value = app.window->property(name);
            return value.canConvert<QJSValue>() ? value.value<QJSValue>().toVariant() : value;
        };
        const QStringList parts = known("doc").toMap()["chunks"].toStringList();
        const QString whole = squash(parts.join(QString()));
        const QVariantList places = known("places").toList();
        const int rows = int(places.size());
        const auto key = [&](Qt::Key k) { QTest::keyClick(app.window, k); };
        const auto same = [&](const QString &read, const char *how) {
            if (read == whole)
                return true;
            int at = 0;
            while (at < qMin(read.size(), whole.size()) && read[at] == whole[at])
                ++at;
            qWarning().noquote() << how << "differs at" << at << "of" << whole.size() << "read" << read.size() << ":" << read.mid(at - 20, 60) << "| not" << whole.mid(at - 20, 60);
            return false;
        };
        const auto place = [&](int row, const char *name) { return places[row].toMap()[name]; };

        // Book, on a wide, a middling and a narrow window.
        QStringList told;
        for (const QSize size : {QSize(1300, 800), QSize(900, 700), QSize(480, 674)}) {
            app.window->resize(size);
            QTRY_COMPARE(app.window->size(), size);
            QTest::qWait(150);
            QTRY_VERIFY_WITH_TIMEOUT(book->property("counted").toBool() && app.leaf() >= 0, 60000);
            const int sides = book->property("sides").toInt();
            const auto opening = [&] { return app.words(0) + (sides > 1 ? app.words(1) : QString()); };
            key(Qt::Key_Home), QTest::keyClick(app.window, Qt::Key_Home, Qt::ControlModifier);
            QCOMPARE(app.leaf(), 0);
            QStringList onward, back;
            for (int last = -1; app.leaf() != last;) {
                last = app.leaf();
                onward << opening();
                key(Qt::Key_PageDown);
            }
            for (int last = -1; app.leaf() != last;) {
                last = app.leaf();
                back.prepend(opening());
                key(Qt::Key_PageUp);
            }
            QVERIFY(same(squash(onward.join(QString())), "forward in Book"));
            QVERIFY(same(squash(back.join(QString())), "back in Book"));
            told << QString::number(onward.size() * sides);
        }

        // Clicks on the contents, and what is on the page then.
        const auto contents = [&](const char *how) {
            app.window->resize(1300, 800);
            app.window->setProperty("panel", true);
            QTest::qWait(150);
            auto *side = app.find("side");
            if (!side)
                return -1;
            int wrong = 0;
            for (int row = 0; row < rows; row += qMax(1, rows / 25)) {
                QQuickItem *entry = nullptr;
                for (auto *view : side->findChildren<QQuickItem *>())
                    if (view->inherits("QQuickListView") && view->isVisible()) {
                        QMetaObject::invokeMethod(view, "positionViewAtIndex", Q_ARG(int, row), Q_ARG(int, 1));
                        QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, entry), Q_ARG(int, row));
                    }
                if (!entry)
                    return -1;
                QTest::mouseClick(app.window, Qt::LeftButton, {}, entry->mapToScene({entry->width() / 2, entry->height() / 2}).toPoint());
                QTest::qWait(app.window->property("bookMode").toInt() == 1 ? 20 : 150);
                if (app.window->property("bookMode").toInt() == 1 && !book->property("counted").toBool()) {
                    // The chapter may still be waiting for its turn to be laid out.
                    QElapsedTimer waited;
                    waited.start();
                    std::ignore = QTest::qWaitFor([&] { return book->property("counted").toBool(); }, 60000);
                    qInfo() << how << "contents" << row << "waited for the layout" << waited.elapsed();
                }
                const int part = place(row, "page").toInt(), start = place(row, "start").toInt();
                const QString there = plain(parts[part].mid(start, 60).trimmed().section('\n', 0, 0)).left(12);
                QString seen;
                if (app.window->property("bookMode").toInt() == 1)
                    seen = app.words(0) + app.words(1);
                else {
                    auto *body = app.find("readerText");
                    auto *port = app.find("viewport");
                    int from = 0;
                    QMetaObject::invokeMethod(body, "positionAt", Q_RETURN_ARG(int, from), Q_ARG(qreal, 1), Q_ARG(qreal, port->property("contentY").toReal()));
                    QMetaObject::invokeMethod(body, "getText", Q_RETURN_ARG(QString, seen), Q_ARG(int, from), Q_ARG(int, from + 1500));
                }
                if (app.window->property("bookMode").toInt() != 1) {
                    // Its line is in view, at the top unless the part ends before.
                    QRectF line;
                    QMetaObject::invokeMethod(app.find("readerText"), "positionToRectangle", Q_RETURN_ARG(QRectF, line), Q_ARG(int, start));
                    auto *port = app.find("viewport");
                    const double top = port->property("contentY").toDouble();
                    if (app.window->property("page").toInt() == part && line.y() >= top - 1 && line.bottom() <= top + port->height() + 1 && (line.y() <= top + 1 || port->property("atYEnd").toBool()))
                        QMetaObject::invokeMethod(app.find("readerText"), "getText", Q_RETURN_ARG(QString, seen), Q_ARG(int, start), Q_ARG(int, start + 100));
                }
                if (!plain(seen).contains(there)) {
                    ++wrong;
                    qWarning().noquote() << how << "contents" << row << place(row, "title").toString() << "should show" << there << "shows" << seen.left(60);
                }
            }
            app.window->setProperty("panel", false);
            QTest::qWait(150);
            return wrong;
        };
        QCOMPARE(contents("Book"), 0);

        // Closed in the middle, it opens there again.
        const auto row = app.window->property("book");
        const auto reopened = [&] {
            QMetaObject::invokeMethod(app.window, "back");
            if (!QTest::qWaitFor([&] { return app.window->property("book").isNull() || !app.window->property("book").isValid(); }))
                return false;
            QMetaObject::invokeMethod(app.window, "openFrom", Q_ARG(QVariant, row), Q_ARG(QVariant, false));
            return QTest::qWaitFor([&] { return known("doc").toMap()["count"].toInt() > 0; }, 20000);
        };
        const int middle = parts.size() / 2;
        QMetaObject::invokeMethod(app.window, "jumpTo", Q_ARG(QVariant, middle), Q_ARG(QVariant, int(parts[middle].size() / 2)), Q_ARG(QVariant, 0));
        QTest::qWait(50);
        const QString here = app.words();
        QVERIFY(reopened());
        QTRY_COMPARE_WITH_TIMEOUT(app.words(), here, 20000);

        // Scroll, a screen at a time.
        app.backend.save("bookMode", 0);
        app.window->setProperty("bookMode", 0);
        auto *body = app.find("readerText");
        auto *port = app.find("viewport");
        QVERIFY(body && port);
        const auto letterAt = [&](double y) {
            int at = 0;
            QMetaObject::invokeMethod(body, "positionAt", Q_RETURN_ARG(int, at), Q_ARG(qreal, 1), Q_ARG(qreal, y));
            return at;
        };
        const auto top = [&] { return port->property("contentY").toDouble(); };
        for (const QSize size : {QSize(1300, 800), QSize(480, 674)}) {
            app.window->resize(size);
            QTRY_COMPARE(app.window->size(), size);
            QMetaObject::invokeMethod(app.window, "jumpTo", Q_ARG(QVariant, 0), Q_ARG(QVariant, 0), Q_ARG(QVariant, 0));
            QTest::qWait(300);
            QString read;
            int screens = 0, skipped = 0;
            for (int part = 0; part < parts.size(); ++part) {
                QCOMPARE(app.window->property("page").toInt(), part);
                QString text;
                QMetaObject::invokeMethod(body, "getText", Q_RETURN_ARG(QString, text), Q_ARG(int, 0), Q_ARG(int, body->property("length").toInt()));
                read += text;
                if (text.size() != parts[part].size() && screens >= 0)
                    ++skipped;
                for (int guard = 0; guard < 400 && app.window->property("page").toInt() == part; ++guard, ++screens) {
                    const double before = top(), tall = port->height();
                    const int lowest = letterAt(before + tall);
                    const bool ended = before + tall >= port->property("contentHeight").toDouble() - 1 || lowest >= text.trimmed().size() - 1;
                    key(Qt::Key_PageDown);
                    if (app.window->property("page").toInt() == part) {
                        if (top() == before)
                            break;
                        QVERIFY2(letterAt(top()) <= lowest, qPrintable(QString("part %1 loses text at %2").arg(part).arg(before)));
                    } else
                        QVERIFY2(ended, qPrintable(QString("part %1 is left before its end").arg(part)));
                }
            }
            QVERIFY(same(squash(read), "Scroll"));
            QCOMPARE(app.window->property("page").toInt(), parts.size() - 1);
            for (int guard = 0; guard < screens * 2 + 10 && (app.window->property("page").toInt() || top() > 1); ++guard) {
                key(Qt::Key_PageUp);
                if (guard % 8 == 0 || top() <= 1)
                    QTest::qWait(1);
            }
            QCOMPARE(app.window->property("page").toInt(), 0);
            told << QString("%1 screens, %2 of %3 parts of another length").arg(screens).arg(skipped).arg(parts.size());
        }
        QCOMPARE(contents("Scroll"), 0);
        QMetaObject::invokeMethod(app.window, "jumpTo", Q_ARG(QVariant, middle), Q_ARG(QVariant, int(parts[middle].size() / 2)), Q_ARG(QVariant, 0));
        QTest::qWait(300);
        const int line = letterAt(top());
        QVERIFY(reopened());
        QTest::qWait(400);
        QCOMPARE(app.window->property("page").toInt(), middle);
        QVERIFY2(qAbs(letterAt(top()) - line) < 120, qPrintable(QString("%1 not %2").arg(letterAt(top())).arg(line)));
        QCOMPARE(app.warnings, QStringList());
        if (qEnvironmentVariableIsSet("BOOKIRO_SAMPLES"))
            qInfo().noquote() << "READ" << QFileInfo(sample).fileName() << whole.size() << "letters," << rows << "contents, pages" << told.join(" / ");
    }

    // Search as a person does it: every place, whatever breaks the line there and
    // whichever quotes the book has. A number is the page number in the bar.
    void searchFindsEveryPlace() {
        Stage app;
        QVERIFY(app.ready());
        QString text = QString("Filler goes here. ").repeated(300);
        text += QString::fromUtf8("\n\nShe didn’t see the white\nwhale at first. ") + QString("More filler. ").repeated(40);
        text += QString::fromUtf8("Then the White whale came, and she didn’t run.\n\n") + QString("Last filler. ").repeated(600);
        write(app.dir.filePath("Whale.txt"), text.toUtf8());
        QVERIFY(app.openNovel(app.dir.filePath("Whale.txt")));
        auto *finder = app.window->findChild<QObject *>("finder");
        const auto search = [&](const QString &words) {
            QTest::keyClick(app.window, Qt::Key_F, Qt::ControlModifier);
            if (!QTest::qWaitFor([&] { return finder->property("opened").toBool(); }))
                return QList<QQuickItem *>();
            for (QChar c : words)
                QTest::keyClick(app.window, c.toLatin1());
            QTest::qWait(300);
            QList<QQuickItem *> found;
            for (auto *row : items(app.window->contentItem(), "found"))
                if (row->isVisible())
                    found << row;
            std::sort(found.begin(), found.end(), [](auto *a, auto *b) { return a->y() < b->y(); });
            return found;
        };
        const auto click = [&](QQuickItem *row) {
            QTest::mouseClick(app.window, Qt::LeftButton, {}, row->mapToScene({row->width() / 2, row->height() / 2}).toPoint());
            return QTest::qWaitFor([&] { return !finder->property("visible").toBool(); });
        };
        auto rows = search("white whale");
        QCOMPARE(rows.size(), 2);
        QVERIFY(click(rows[1]));
        QTRY_VERIFY((app.words() + app.words(1)).contains("White whale came"));
        const auto hit = app.find("book")->property("hit").value<QJSValue>();
        QCOMPARE(hit.property("to").toInt() - hit.property("from").toInt(), 11);
        QTest::keyClick(app.window, Qt::Key_Home);
        QTRY_COMPARE(app.leaf(), 0);
        QCOMPARE(search("didn't").size(), 2);
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!finder->property("visible").toBool());

        const int total = app.find("book")->property("total").toInt();
        QVERIFY(total > 6);
        rows = search(QString::number(total));
        QVERIFY(!rows.isEmpty());
        QVERIFY(click(rows[0]));
        QTRY_COMPARE(app.leaf(), (total - 1) / 2 * 2);
        QCOMPARE(app.warnings, QStringList());
    }

    // In the scrolling view a letter is where the document has it, however the lines
    // and spaces of a plain text fall, or a highlight lands beside its words.
    void scrollKeepsEveryLetterInPlace() {
        Stage app;
        QVERIFY(app.ready());
        QString text = "A Poem\n\n";
        for (int i = 0; i < 40; ++i)
            text += QString("Line %1  has two spaces,\n      and this one  begins further in.\n\n").arg(i);
        write(app.dir.filePath("Poem.txt"), text.toUtf8());
        QVERIFY(app.openNovel(app.dir.filePath("Poem.txt")));
        app.backend.save("bookMode", 0);
        app.window->setProperty("bookMode", 0);
        QTest::qWait(300);
        auto *body = app.find("readerText");
        QVERIFY(body);
        const auto read = app.window->property("doc");
        const QString part = (read.canConvert<QJSValue>() ? read.value<QJSValue>().toVariant() : read).toMap()["chunks"].toStringList().value(0);
        const auto letters = [&](int from, int to) {
            QString found;
            QMetaObject::invokeMethod(body, "getText", Q_RETURN_ARG(QString, found), Q_ARG(int, from), Q_ARG(int, to));
            return found.replace(QChar::LineSeparator, '\n').replace(QChar::ParagraphSeparator, '\n').replace(QChar::Nbsp, ' ');
        };
        QCOMPARE(letters(0, body->property("length").toInt()), part);
        const int at = int(part.indexOf("Line 7 "));
        QVERIFY(at > 0);
        QVariantMap mark{{"page", 0}, {"start", at}, {"end", at + 6}, {"label", "Line 7"}, {"updated", 1}};
        app.window->setProperty("marks", QVariantList{mark});
        QTRY_COMPARE(letters(0, body->property("length").toInt()), part);

        // The line endings of Windows are one break each, and still a letter.
        const int lines = body->property("lineCount").toInt();
        write(app.dir.filePath("Windows.txt"), text.replace("\n", "\r\n").toUtf8());
        app.backend.run("scan", app.dir.filePath("Windows.txt"));
        const QString first = part.left(6);
        QTRY_VERIFY(letters(0, 9) == first + " \n ");
        QCOMPARE(letters(0, body->property("length").toInt()).size(), text.size());
        QCOMPARE(body->property("lineCount").toInt(), lines);
        QCOMPARE(app.warnings, QStringList());
    }

    // Scrolling, turning, choosing words and hiding the bars share one paper, so none
    // may set off another.
    void scrollGesturesKeepApart() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Novel", 300)));
        app.backend.save("bookMode", 0);
        app.window->setProperty("bookMode", 0);
        QTest::qWait(300);
        auto *w = app.window;
        auto *port = app.find("viewport");
        auto *body = app.find("readerText");
        QVERIFY(port && body);
        const auto top = [&] { return port->property("contentY").toDouble(); };
        const auto part = [&] { return w->property("page").toInt(); };
        const auto bare = [&] { return w->property("readingOnly").toBool(); };
        const auto chosen = [&] { return body->property("selectedText").toString(); };
        const auto spot = [&](double x, double y) { return port->mapToScene({port->width() * x, port->height() * y}).toPoint(); };
        const int pause = QGuiApplication::styleHints()->mouseDoubleClickInterval() + 100;
        const auto roll = [&](int notches, int apart, int delta = -120, QPoint pixels = {}) {
            QElapsedTimer since;
            qint64 slowest = 0;
            for (int i = 0; i < notches; ++i) {
                since.start();
                rollWheel(w, spot(0.5, 0.5), {0, delta}, pixels);
                QTest::qWait(apart);
                slowest = qMax(slowest, since.elapsed());
            }
            return slowest;
        };
        const auto toEnd = [&] {
            QTest::keyClick(w, Qt::Key_End);
            return QTest::qWaitFor([&] { return port->property("atYEnd").toBool() && top() > 10; });
        };

        // A wheel that arrives at the end stops there, and turns once it is asked again.
        QVERIFY(toEnd());
        QVERIFY(port->setProperty("contentY", top() - 150));
        if (roll(25, 20) > 80)
            QSKIP("Too busy a machine to roll without a pause");
        QTest::qWait(50);
        QCOMPARE(part(), 0);
        QVERIFY(port->property("atYEnd").toBool());
        QTest::qWait(300);
        roll(1, 200);
        QCOMPARE(part(), 1);
        QCOMPARE(top(), 0.0);
        roll(1, 500);
        QCOMPARE(part(), 1);
        QVERIFY(top() > 0);
        // And back, to the end of the part before.
        QTest::keyClick(w, Qt::Key_Home);
        QTRY_COMPARE(top(), 0.0);
        QTest::qWait(300);
        roll(1, 300, 120);
        QCOMPARE(part(), 0);
        QTRY_VERIFY(port->property("atYEnd").toBool());

        // One long sweep over a touchpad turns once, and its momentum doesn't
        // run on into the new part.
        QTest::qWait(300);
        if (roll(30, 15, -30, {0, -20}) > 80)
            QSKIP("Too busy a machine to roll without a pause");
        QCOMPARE(part(), 1);
        QCOMPARE(top(), 0.0);
        QTest::qWait(300);

        // Two quick presses choose a word and leave the bars. One lets it go again.
        roll(3, 300);
        QTRY_VERIFY(!port->property("moving").toBool());
        QRectF box;
        int here = 0;
        QMetaObject::invokeMethod(body, "positionAt", Q_RETURN_ARG(int, here), Q_ARG(qreal, body->width() / 2), Q_ARG(qreal, top() + port->height() / 2));
        QString all;
        QMetaObject::invokeMethod(body, "getText", Q_RETURN_ARG(QString, all), Q_ARG(int, 0), Q_ARG(int, body->property("length").toInt()));
        here = int(all.indexOf("valley", here)) + 2;
        QVERIFY(here > 2);
        QMetaObject::invokeMethod(body, "positionToRectangle", Q_RETURN_ARG(QRectF, box), Q_ARG(int, here));
        const QPoint text = body->mapToScene(box.center() + QPointF(2, 0)).toPoint();
        const double still = top();
        QVERIFY(QRectF(0, 0, w->width(), w->height()).contains(text));
        QTest::mouseDClick(w, Qt::LeftButton, {}, text);
        QTest::qWait(pause);
        QCOMPARE(chosen(), QString("valley"));
        QVERIFY(!bare());
        QTest::mouseClick(w, Qt::LeftButton, {}, text);
        QTest::qWait(pause);
        QVERIFY(chosen().isEmpty());
        QVERIFY(!bare());
        // The next hides the bars.
        QTest::mouseClick(w, Qt::LeftButton, {}, text);
        QTRY_VERIFY(bare());
        QTest::qWait(pause);
        QTest::mouseClick(w, Qt::LeftButton, {}, spot(0.5, 0.5));
        QTRY_VERIFY(!bare());
        QTest::qWait(pause);

        // Words chosen by a drag that ends at the edge don't turn.
        QTest::mousePress(w, Qt::LeftButton, {}, text);
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(w, text + (spot(0.9, 0.6) - text) * i / 8);
        QTest::mouseRelease(w, Qt::LeftButton, {}, spot(0.9, 0.6));
        QTest::qWait(pause);
        QVERIFY(!chosen().isEmpty());
        QVERIFY(qAbs(top() - still) < 60);
        QCOMPARE(part(), 1);
        QVERIFY(!bare());
        QTest::mouseClick(w, Qt::LeftButton, {}, spot(0.96, 0.5));
        QTest::qWait(100);
        QVERIFY(chosen().isEmpty());

        // A finger scrolls without choosing, and one that stops a flick only stops it.
        std::unique_ptr<QPointingDevice> screen(QTest::createTouchDevice());
        const auto drag = [&](double from, double to, int steps, int rest) {
            QTest::touchEvent(w, screen.get()).press(0, spot(0.5, from), w);
            for (int i = 1; i <= steps; ++i) {
                QTest::qWait(8);
                QTest::touchEvent(w, screen.get()).move(0, spot(0.5, from + (to - from) * i / steps), w);
            }
            QTest::qWait(rest);
            QTest::touchEvent(w, screen.get()).release(0, spot(0.5, to), w);
        };
        drag(0.8, 0.7, 4, 100);
        const double before = top();
        drag(0.8, 0.3, 12, 150);
        QTest::qWait(pause);
        QVERIFY(top() > before + 100);
        QVERIFY(chosen().isEmpty());
        QVERIFY(!bare());
        drag(0.8, 0.4, 8, 0);
        if (QTest::qWaitFor([&] { return port->property("moving").toBool(); }, 200)) {
            QTest::touchEvent(w, screen.get()).press(0, spot(0.5, 0.5), w);
            QTest::qWait(30);
            QTest::touchEvent(w, screen.get()).release(0, spot(0.5, 0.5), w);
            QTest::qWait(pause);
            QVERIFY(!bare());
        }
        // A finger that rests hides nothing.
        QTest::touchEvent(w, screen.get()).press(0, spot(0.5, 0.5), w);
        QTest::qWait(900);
        QTest::touchEvent(w, screen.get()).release(0, spot(0.5, 0.5), w);
        QTest::qWait(pause);
        QVERIFY(!bare());
        QCOMPARE(app.warnings, QStringList());
    }

    // Every control of the reader, used as a person does and judged by what comes of it.
    void readerControlsDoWhatTheySay_data() {
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("width");
        const char *kinds[] = {"scroll", "book", "pictures"};
        // One size of each view, and all of them with `bin/test -C Sweep -L sweep`.
        const bool whole = qEnvironmentVariableIsSet("BOOKIRO_SWEEP");
        const int usual[] = {480, 1300, 0};
        for (int kind = 0; kind < 3; ++kind)
            for (int width : {1300, 900, 480, 0})
                if (whole || width == usual[kind])
                    QTest::newRow(qPrintable(QString("%1 %2").arg(kinds[kind]).arg(width ? QString::number(width) : "compact"))) << kind << width;
    }
    void readerControlsDoWhatTheySay() {
        QFETCH(int, kind);
        QFETCH(int, width);
        Stage app;
        QVERIFY(app.ready());
        app.backend.save("bookMode", kind == 0 ? 0 : 1);
        app.window->setProperty("bookMode", kind == 0 ? 0 : 1);
        QString path = app.dir.filePath("Tale.html");
        if (kind == 2) {
            QStringList leaves{"-m", "zipfile", "-c", path = app.dir.filePath("Comic.cbz")};
            for (int i = 0; i < 8; ++i) {
                QImage leaf(300, 450, QImage::Format_RGB32);
                leaf.fill(QColor::fromHsv(i * 40, 200, 200));
                leaves << app.dir.filePath(QString("%1.png").arg(i));
                QVERIFY(leaf.save(leaves.last()));
            }
            QCOMPARE(QProcess::execute("python3", leaves), 0);
        } else {
            QString html;
            for (int i = 1; i <= 8; ++i) {
                html += QString("<h1>Chapter %1</h1>").arg(i);
                for (int k = 0; k < 30; ++k)
                    html += QString("<p>In %1.%2 the snow lay deep over the valley%3 and nobody had been there since the war, so they went on.</p>").arg(i).arg(k).arg(i == 6 && k == 9 ? " where a zebra stood" : "");
            }
            write(path, html.toUtf8());
        }
        app.backend.run("scan", path);
        const auto known = [&](const char *name) {
            const auto value = app.window->property(name);
            return value.canConvert<QJSValue>() ? value.value<QJSValue>().toVariant() : value;
        };
        // A picture is there once no page is being drawn: the one before it stays till then.
        const auto drawn = [&] {
            for (const auto *job : app.backend.findChildren<QProcess *>())
                if (job->property("op") == "read")
                    return false;
            return true;
        };
        const auto loaded = [&] { return drawn() && known("doc").toMap()["count"].toInt() > 0; };
        QTRY_VERIFY_WITH_TIMEOUT(loaded(), 10000);
        QQuickWindow *w = app.window;
        if (width)
            app.window->resize(width, 760);
        else {
            QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
            w = app.window->findChild<QQuickWindow *>("pocket");
            QVERIFY(w);
            QTRY_VERIFY(w->isVisible());
            w->requestActivate();
            QTRY_VERIFY(w->isActive());
        }
        QTest::qWait(400);
        const auto find = [&](const char *name) { return item(w->contentItem(), name); };
        if (kind == 1)
            QTRY_VERIFY(find("book") && find("book")->property("counted").toBool());

        QStringList wrong;
        const auto check = [&](bool good, const char *what) {
            if (!good)
                wrong << what;
            return good;
        };
        const auto page = [&] { return app.window->property("page").toInt(); };
        const auto top = [&] { return find("viewport")->property("contentY").toDouble(); };
        // Where the reader is, in the order of the book.
        const auto place = [&]() -> double {
            if (!QTest::qWaitFor(loaded, 20000))
                return -1;
            if (kind == 1)
                return find("book")->property("opening").toInt();
            return page() * 1e6 + top();
        };
        // The place is restored a twentieth of a second after a part is shown.
        const auto rest = [&] {
            std::ignore = QTest::qWaitFor(drawn, 20000);
            QTest::qWait(kind == 1 ? 20 : 70);
            QCoreApplication::processEvents();
        };
        // What is animated or searched for takes longer on a busy machine.
        const auto soon = [](const auto &done) { return QTest::qWaitFor(done, 5000); };
        const auto shown = [&](const QString &words) {
            if (kind == 1) {
                for (const char *host : {"firstPage", "secondPage"})
                    for (auto *print : find(host) ? items(find(host), "print") : QList<QQuickItem *>()) {
                        QString text;
                        QMetaObject::invokeMethod(print, "getText", Q_RETURN_ARG(QString, text), Q_ARG(int, 0), Q_ARG(int, print->property("length").toInt()));
                        if (print->isVisible() && text.contains(words))
                            return true;
                    }
                return false;
            }
            auto *body = find("readerText");
            QString text;
            QMetaObject::invokeMethod(body, "getText", Q_RETURN_ARG(QString, text), Q_ARG(int, 0), Q_ARG(int, body->property("length").toInt()));
            const int at = int(text.indexOf(words));
            QRectF box;
            QMetaObject::invokeMethod(body, "positionToRectangle", Q_RETURN_ARG(QRectF, box), Q_ARG(int, at));
            return at >= 0 && box.y() >= top() - 2 && box.bottom() <= top() + find("viewport")->height() + 2;
        };
        // What can be seen and pressed, by its name or its text.
        std::function<QQuickItem *(QQuickItem *, const char *, const QString &)> seek = [&](QQuickItem *from, const char *what, const QString &text) -> QQuickItem * {
            for (auto *child : from->childItems()) {
                if (!child->isVisible())
                    continue;
                if (child->inherits("QQuickAbstractButton")) {
                    // A line of a list has its words in the model.
                    const auto own = child->property("modelData");
                    const auto row = own.canConvert<QJSValue>() ? own.value<QJSValue>().toVariant() : own;
                    const auto said = child->property(what).toString();
                    if (!said.isEmpty() ? said.startsWith(text) : what == QByteArray("text") && (row.toString().startsWith(text) || row.toMap()["title"] == text || row.toMap()["label"].toString() + '\n' == text))
                        return child;
                }
                if (auto *found = seek(child, what, text))
                    return found;
            }
            return nullptr;
        };
        const auto middle = [](QQuickItem *what) { return what->mapToScene({what->width() / 2, what->height() / 2}).toPoint(); };
        const auto click = [&](const char *what, const QString &text) {
            auto *button = seek(w->contentItem(), what, text);
            if (!button)
                return false;
            QTest::mouseClick(w, Qt::LeftButton, {}, middle(button));
            rest();
            return true;
        };
        const auto tip = [&](const char *text) { return click("tip", text); };
        const auto label = [&](const char *text) { return click("text", text); };
        const auto key = [&](Qt::Key k, Qt::KeyboardModifiers m = {}) { QTest::keyClick(w, k, m); rest(); };
        const auto desk = [&](double x, double y) {
            auto *area = find(kind == 1 ? "book" : "viewport");
            return area->mapToScene({area->width() * x, area->height() * y}).toPoint();
        };
        // There and back again.
        const auto pair = [&](const char *what, const std::function<void()> &onward, const std::function<void()> &back) {
            const double from = place();
            onward();
            const double to = place();
            back();
            if (!(to > from && qAbs(place() - from) < 40))
                qWarning().noquote() << what << from << to << place();
            check(to > from && qAbs(place() - from) < 40, what);
        };
        // From the middle of the book, where either way is open.
        for (int i = 0; i < 3; ++i)
            key(Qt::Key_PageDown);

        pair("page buttons", [&] { check(label("󰅂"), "next button"); }, [&] { check(label("󰅁"), "previous button"); });
        pair("wheel", [&] { rollWheel(w, desk(0.5, 0.5), {0, -120}); rest(); QTest::qWait(400); }, [&] { rollWheel(w, desk(0.5, 0.5), {0, 120}); rest(); QTest::qWait(400); });
        pair("edges", [&] { QTest::mouseClick(w, Qt::LeftButton, {}, desk(0.96, 0.5)); rest(); }, [&] { QTest::mouseClick(w, Qt::LeftButton, {}, desk(0.04, 0.5)); rest(); });
        pair("arrows", [&] { key(Qt::Key_Right); }, [&] { key(Qt::Key_Left); });
        pair("page keys", [&] { key(Qt::Key_PageDown); }, [&] { key(Qt::Key_PageUp); });
        pair("space", [&] { key(Qt::Key_Space); }, [&] { key(Qt::Key_Space, Qt::ShiftModifier); });
        std::unique_ptr<QPointingDevice> screen(QTest::createTouchDevice());
        const auto tap = [&](QPoint at) {
            QTest::touchEvent(w, screen.get()).press(0, at, w);
            QTest::touchEvent(w, screen.get()).release(0, at, w);
            rest();
        };
        const auto swipe = [&](QPoint from, QPoint to) {
            QTest::touchEvent(w, screen.get()).press(0, from, w);
            for (int i = 1; i <= 12; ++i) {
                QTest::qWait(8);
                QTest::touchEvent(w, screen.get()).move(0, from + (to - from) * i / 12, w);
            }
            QTest::qWait(120);
            QTest::touchEvent(w, screen.get()).release(0, to, w);
            rest();
            QTest::qWait(300);
        };
        pair("finger on the edges", [&] { tap(desk(0.95, 0.5)); }, [&] { tap(desk(0.05, 0.5)); });
        // Qt loses the first drag of a finger over a text, in a bare one too.
        if (kind == 0)
            swipe(desk(0.5, 0.8), desk(0.5, 0.7));
        if (kind == 0)
            pair("finger drags the text", [&] { swipe(desk(0.5, 0.8), desk(0.5, 0.3)); }, [&] { swipe(desk(0.5, 0.3), desk(0.5, 0.8)); });
        else if (kind == 1)
            pair("finger swipes", [&] { swipe(desk(0.85, 0.5), desk(0.15, 0.5)); }, [&] { swipe(desk(0.15, 0.5), desk(0.85, 0.5)); });
        key(Qt::Key_End, Qt::ControlModifier);
        if (kind == 1)
            check(find("book")->property("share").toDouble() > 0.99, "ctrl+end goes to the end");
        else
            check(page() == known("doc").toMap()["count"].toInt() - 1 && find("viewport")->property("atYEnd").toBool(), "ctrl+end goes to the end");
        key(Qt::Key_Home, Qt::ControlModifier);
        check(place() == 0, "ctrl+home goes to the beginning");
        if (kind == 2)
            key(Qt::Key_PageDown);

        // A press on the slider, and its handle held and let go.
        auto *where = find("where");
        QVERIFY(where && find("viewport"));
        const auto along = [&](double x) { return where->mapToScene({12 + (where->width() - 24) * x, where->height() / 2}).toPoint(); };
        const auto share = [&] { return where->property("visualPosition").toDouble(); };
        QTest::mouseClick(w, Qt::LeftButton, {}, along(0.6));
        rest();
        check(qAbs(share() - 0.6) < 0.1, "press on the slider");
        const double there = share();
        QTest::mousePress(w, Qt::LeftButton, {}, along(there));
        for (double x = there; x > 0.3; x -= 0.05)
            QTest::mouseMove(w, along(x));
        QTest::mouseMove(w, along(0.3));
        QTest::mouseRelease(w, Qt::LeftButton, {}, along(0.3));
        rest();
        check(qAbs(share() - 0.3) < 0.1, "drag of the slider");

        // The bars go and come back.
        QTest::mouseClick(w, Qt::LeftButton, {}, desk(0.5, 0.5));
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 100);
        check(soon([&] { return app.window->property("readingOnly").toBool() && !find("where")->isVisible(); }), "press in the middle hides the bars");
        QTest::mouseClick(w, Qt::LeftButton, {}, desk(0.5, 0.5));
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 100);
        check(soon([&] { return !app.window->property("readingOnly").toBool() && find("where")->isVisible(); }), "press in the middle shows the bars");

        // Contents.
        check(tip("Contents") && find("side")->isVisible(), "contents button");
        if (kind < 2) {
            check(label("Chapter 5") && shown("Chapter 5"), "a line of the contents");
            check(find("side")->isVisible() == app.window->property("docked").toBool(), "contents stay only where there is room");
        }
        if (find("side")->isVisible())
            check(tip("Contents") && !find("side")->isVisible(), "contents button closes them");

        // Search.
        check(tip("Find text"), "search button");
        QTest::qWait(250);
        for (QChar c : QString(kind == 2 ? "3" : "a zebra"))
            QTest::keyClick(w, c.toLatin1());
        QTest::qWait(300);
        const auto hit = [&] { auto *found = find("found"); return found && found->isVisible(); };
        if (check(soon(hit), "search finds")) {
            auto *found = find("found");
            QTest::mouseClick(w, Qt::LeftButton, {}, middle(found));
            QTest::qWait(300);
            rest();
            check(soon([&] { return kind == 2 ? page() == 2 : shown("a zebra"); }), "search shows what it found");
        }

        // A bookmark, away, back to it, and gone.
        const auto marks = [&] { return known("marks").toList(); };
        const double marked = place();
        check(tip("Bookmark or highlight") && marks().size() == 1, "bookmark button");
        key(Qt::Key_PageDown);
        key(Qt::Key_PageDown);
        check(tip("Contents") && label("Bookmarks  1"), "bookmarks tab");
        check(label("Bookmark\n"), "a line of the bookmarks");
        QTest::qWait(200);
        if (!check(soon([&] { return qAbs(place() - marked) < 40; }), "bookmark leads back"))
            qWarning() << "bookmark" << marked << place();
        if (!find("side")->isVisible())
            tip("Contents");
        check(tip("Remove") && marks().isEmpty(), "bookmark is removed");
        if (find("side")->isVisible())
            tip("Contents"), QTest::qWait(150);
        check(!find("side")->isVisible(), "the panel is closed");

        // Words chosen with the mouse, and marked.
        if (kind < 2) {
            QQuickItem *text = kind == 0 ? find("readerText") : nullptr;
            for (auto *print : kind == 1 ? items(find("firstPage"), "print") : QList<QQuickItem *>())
                if (print->isVisible())
                    text = print;
            QVERIFY(text);
            // On words, from the first to the last of a sentence's beginning.
            const auto spot = [&](int letter) {
                QRectF box;
                QMetaObject::invokeMethod(text, "positionToRectangle", Q_RETURN_ARG(QRectF, box), Q_ARG(int, letter));
                return text->mapToScene(box.center() + QPointF(1, 0)).toPoint();
            };
            int first = 0;
            if (kind == 0)
                QMetaObject::invokeMethod(text, "positionAt", Q_RETURN_ARG(int, first), Q_ARG(qreal, 1), Q_ARG(qreal, top() + 80));
            QString all;
            QMetaObject::invokeMethod(text, "getText", Q_RETURN_ARG(QString, all), Q_ARG(int, 0), Q_ARG(int, text->property("length").toInt()));
            first = int(all.indexOf("the snow", first));
            const QPoint from = spot(first), to = spot(first + 8);
            QTest::mousePress(w, Qt::LeftButton, {}, from);
            for (int i = 1; i <= 6; ++i)
                QTest::mouseMove(w, from + (to - from) * i / 6);
            QTest::mouseRelease(w, Qt::LeftButton, {}, to);
            QTest::qWait(100);
            check(app.window->property("selecting").toBool(), "the mouse selects");
            check(tip("Bookmark or highlight") && marks().size() == 1, "highlight button");
            const auto mark = marks().value(0).toMap();
            const QString words = known("doc").toMap()["chunks"].toStringList().value(mark["page"].toInt()).mid(mark["start"].toInt(), mark["end"].toInt() - mark["start"].toInt());
            const auto even = [](QString text) { return text.simplified().remove(' '); };
            if (!check(!words.isEmpty() && even(words) == even(mark["label"].toString()), "the words marked are those chosen"))
                qWarning() << "marked" << words << "chosen" << mark["label"].toString();
            check(!app.window->property("selecting").toBool(), "the selection is let go");
        }

        // The letters.
        const auto menu = [&] { return app.window->findChild<QObject *>("typeMenu")->property("visible").toBool(); };
        const int size = app.window->property("typeSize").toInt();
        check(click("text", "Aa") && menu(), "text button");
        QTest::qWait(200);
        if (kind == 2) {
            check(label("A+") && label("A+") && app.window->property("zoom").toDouble() > 1.4, "larger");
            check(label("A−") && label("A−") && app.window->property("zoom").toDouble() == 1, "smaller");
        } else {
            check(label("A+") && app.window->property("typeSize").toInt() == size + 2, "larger");
            check(label("A−") && app.window->property("typeSize").toInt() == size, "smaller");
            check(label("Sans") && app.window->property("typeface").toInt() == 1, "sans");
            check(label("Serif") && app.window->property("typeface").toInt() == 0, "serif");
            check(label("Airy") && app.window->property("leading").toDouble() == 1.7, "airy");
            check(label("Normal") && app.window->property("leading").toDouble() == 1.45, "normal");
        }
        key(Qt::Key_Escape);
        check(soon([&] { return !menu(); }) && known("book").toMap().size(), "escape closes only the menu");

        // A picture that is larger than the page is rolled through before it turns.
        if (kind == 2) {
            key(Qt::Key_Home, Qt::ControlModifier);
            app.window->setProperty("zoom", 1.5);
            auto *port = find("viewport");
            const QPointF middle = port->mapToScene({port->width() / 2, port->height() / 2});
            const auto notch = [&](int delta) {
                rollWheel(w, middle, {0, delta});
                QTest::qWait(200);
            };
            notch(-120);
            check(soon([&] { return page() == 0 && top() > 0; }), "the wheel moves an enlarged picture");
            const auto low = [&] { return top() >= port->property("contentHeight").toDouble() - port->height() - 1; };
            for (int i = 0; i < 40 && !low(); ++i)
                notch(-120);
            check(page() == 0 && low(), "the wheel reaches its end");
            notch(-120);
            rest();
            check(soon([&] { return page() == 1; }), "and turns from there");
            rest();
            notch(120);
            rest();
            check(soon([&] { return page() == 0 && low(); }), "back is to the end of the picture before");
            app.window->setProperty("zoom", 1);
        }

        if (width >= 900) {
            check(tip("Full screen") && w->visibility() == QWindow::FullScreen, "full screen button");
            key(Qt::Key_F11);
            check(w->visibility() != QWindow::FullScreen, "F11 leaves it");
            QTest::qWait(200);
        }
        check(tip("Library"), "back button");
        QTRY_VERIFY(known("book").toMap().isEmpty());
        QCOMPARE(app.warnings, QStringList());
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join("; ")));
    }

    // Every page of a PDF or a comic, to the end and back, with none skipped when the
    // key is pressed faster than a page is drawn.
    void everyPictureOfABookIsTurned_data() {
        QTest::addColumn<QString>("sample");
        QTest::newRow("made") << QString();
        const QDir samples(qEnvironmentVariable("BOOKIRO_SAMPLES", "/nowhere"));
        for (const QString &name : samples.entryList({"*.pdf", "*.cbz"}, QDir::Files))
            QTest::newRow(qPrintable(name)) << samples.filePath(name);
    }
    void everyPictureOfABookIsTurned() {
        QFETCH(QString, sample);
        Stage app;
        QVERIFY(app.ready());
        if (sample.isEmpty()) {
            QStringList leaves{"-m", "zipfile", "-c", sample = app.dir.filePath("Comic.cbz")};
            for (int i = 0; i < 12; ++i) {
                QImage leaf(300, 450, QImage::Format_RGB32);
                leaf.fill(QColor::fromHsv(i * 25, 200, 200));
                leaves << app.dir.filePath(QString("%1.png").arg(i, 2, 10, QChar('0')));
                QVERIFY(leaf.save(leaves.last()));
            }
            QCOMPARE(QProcess::execute("python3", leaves), 0);
        }
        app.backend.run("scan", sample);
        const auto doc = [&] {
            const auto value = app.window->property("doc");
            return (value.canConvert<QJSValue>() ? value.value<QJSValue>().toVariant() : value).toMap();
        };
        const auto page = [&] { return app.window->property("page").toInt(); };
        const auto loaded = [&] { return !doc()["image"].toString().isEmpty(); };
        QTRY_VERIFY_WITH_TIMEOUT(loaded(), 30000);
        const int count = doc()["count"].toInt();
        QVERIFY(count > 1);
        // The picture itself, as it is drawn.
        auto *port = app.find("viewport");
        QVERIFY(port);
        const auto drawn = [&] {
            for (auto *found : port->findChildren<QQuickItem *>())
                if (found->inherits("QQuickImage") && found->isVisible() && found->property("status").toInt() == 1)
                    return found->property("source").toUrl() == QUrl(doc()["image"].toString()) && found->property("paintedWidth").toDouble() > 50;
            return false;
        };
        // Each page has a picture of its own, so the one before it won't do.
        QMap<int, QString> pictures;
        const auto arrives = [&](int goal) {
            return QTest::qWaitFor([&] {
                const QString now = doc()["image"].toString();
                if (page() != goal || !drawn() || pictures.key(now, goal) != goal || pictures.value(goal, now) != now)
                    return false;
                pictures[goal] = now;
                return true;
            }, 20000);
        };
        const auto key = [&](Qt::Key k, Qt::KeyboardModifiers with = {}) { QTest::keyClick(app.window, k, with); };
        QVERIFY(arrives(0));

        // At most a hundred from either end.
        const int far = qMin(count - 1, 100);
        for (int i = 1; i <= far; ++i) {
            key(Qt::Key_PageDown);
            QVERIFY2(arrives(i), qPrintable(QString("page %1 of %2").arg(i + 1).arg(count)));
        }
        key(Qt::Key_End, Qt::ControlModifier);
        QVERIFY(arrives(count - 1));
        key(Qt::Key_PageDown);
        QTest::qWait(50);
        QCOMPARE(page(), count - 1);
        for (int i = 1; i <= far; ++i) {
            key(Qt::Key_PageUp);
            QVERIFY2(arrives(count - 1 - i), qPrintable(QString("back at page %1 of %2").arg(count - i).arg(count)));
        }

        // Pressed five times at once, it is five pages on.
        key(Qt::Key_Home, Qt::ControlModifier);
        QVERIFY(arrives(0));
        const int quick = qMin(5, count - 1);
        for (int i = 0; i < quick; ++i)
            key(Qt::Key_PageDown);
        QVERIFY2(arrives(quick), qPrintable(QString("%1 presses, page %2").arg(quick).arg(page() + 1)));
        for (int i = 0; i < quick; ++i)
            key(Qt::Key_PageUp);
        QVERIFY2(arrives(0), qPrintable(QString("back at page %1").arg(page() + 1)));

        // Closed in the middle, it opens there again.
        const auto row = app.window->property("book");
        QMetaObject::invokeMethod(app.window, "jumpTo", Q_ARG(QVariant, count / 2), Q_ARG(QVariant, 0), Q_ARG(QVariant, 0));
        QVERIFY(arrives(count / 2));
        QMetaObject::invokeMethod(app.window, "back");
        QTest::qWait(400);
        QMetaObject::invokeMethod(app.window, "openFrom", Q_ARG(QVariant, row), Q_ARG(QVariant, false));
        QVERIFY(arrives(count / 2));
        QCOMPARE(app.warnings, QStringList());
    }

    // A new picture is shown at its place at once, and a wheel right after isn't undone.
    void aPictureKeepsTheWheelThatFollows() {
        Stage app;
        QVERIFY(app.ready());
        QStringList leaves{"-m", "zipfile", "-c", app.dir.filePath("Comic.cbz")};
        for (int i = 0; i < 3; ++i) {
            QImage leaf(300, 450, QImage::Format_RGB32);
            leaf.fill(QColor::fromHsv(i * 80, 200, 200));
            leaves << app.dir.filePath(QString("%1.png").arg(i));
            QVERIFY(leaf.save(leaves.last()));
        }
        QCOMPARE(QProcess::execute("python3", leaves), 0);
        QSignalSpy drawn(&app.backend, &Backend::result);
        app.backend.run("scan", leaves[3]);
        QTRY_VERIFY_WITH_TIMEOUT(drawn.size() == 2, 20000);
        QTest::qWait(300);
        QVERIFY(app.window->setProperty("zoom", 1.5));
        auto *port = app.find("viewport");
        QVERIFY(port);
        const auto top = [&] { return port->property("contentY").toDouble(); };
        const auto end = [&] { return port->property("contentHeight").toDouble() - port->height(); };
        const auto roll = [&](int delta) {
            rollWheel(app.window, port->mapToScene({port->width() / 2, port->height() / 2}), {0, delta});
        };
        double first = -1;
        int way = -120;
        connect(&app.backend, &Backend::result, app.window, [&] {
            first = top();
            roll(way);
        });
        QVERIFY(port->setProperty("contentY", end()));
        QTest::keyClick(app.window, Qt::Key_PageDown);
        QTRY_VERIFY_WITH_TIMEOUT(first >= 0, 20000);
        QCOMPARE(first, 0.0);
        QTest::qWait(400);
        QCOMPARE(app.window->property("page").toInt(), 1);
        QVERIFY(top() > 0);
        // Backward it begins at its end.
        QVERIFY(port->setProperty("contentY", 0));
        QTest::qWait(200);
        first = -1;
        way = 120;
        QTest::keyClick(app.window, Qt::Key_PageUp);
        QTRY_VERIFY_WITH_TIMEOUT(first >= 0, 20000);
        QVERIFY(qAbs(first - end()) < 1);
        QTest::qWait(400);
        QCOMPARE(app.window->property("page").toInt(), 0);
        QVERIFY(top() < end() - 1);
        QCOMPARE(app.warnings, QStringList());
    }

    // A PDF that can't be opened says why, and leaves the shelf in use.
    void aSpoiledPictureBookSaysWhy() {
        Stage app;
        QVERIFY(app.ready());
        QStringList spoiled{app.dir.filePath("Spoiled.pdf")};
        write(spoiled[0], "%PDF-1.4\nnothing more");
        const QString locked = qEnvironmentVariable("BOOKIRO_SAMPLES", "/nowhere") + "/locked/locked.pdf";
        if (QFile::exists(locked))
            spoiled << locked;
        for (const QString &path : spoiled) {
            app.window->setProperty("message", "");
            app.backend.run("scan", path);
            QTRY_COMPARE_WITH_TIMEOUT(app.window->property("message").toString(), QString("The PDF is damaged or password protected"), 10000);
            QTRY_VERIFY(app.window->property("book").isNull() || !app.window->property("book").isValid());
        }
        QCOMPARE(app.warnings, QStringList());
    }

    // A chapter of one page leaves the page beside it blank. However often such an
    // opening is shown again, the pages still turn.
    void blankPagesAreNotUsedUp() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Novel", 300)));
        QVariantMap doc;
        doc["count"] = 4;
        doc["chunks"] = QStringList{"Title", QString("one two three ").repeated(20), "Third", "Fourth"};
        doc["files"] = QVariantList{0, 1, 2, 3};
        app.window->setProperty("doc", doc);
        QMetaObject::invokeMethod(app.window, "openAt", Q_ARG(QVariant, 0), Q_ARG(QVariant, 0), Q_ARG(QVariant, 0));
        QTRY_VERIFY(app.words() == "Title" && app.find("book")->property("counted").toBool());
        QCOMPARE(app.words(1), QString());
        for (int i = 0; i < 9; ++i)
            QMetaObject::invokeMethod(app.find("book"), "settle");
        QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_VERIFY(app.words().startsWith("one two"));
        QTest::keyClick(app.window, Qt::Key_End, Qt::ControlModifier);
        QTRY_COMPARE(app.words(), QString("Fourth"));
        QTest::keyClick(app.window, Qt::Key_Left);
        QTRY_COMPARE(app.words(), QString("Third"));
        QCOMPARE(app.warnings, QStringList());
    }

    void bookTurnsByEveryMeans() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Novel", 300)));
        auto *book = app.find("book");
        const int sides = book->property("sides").toInt();
        QCOMPARE(sides, 2);
        QVERIFY(app.words().startsWith("<0>"));
        QVERIFY(app.words(1).size() > 20);
        QCOMPARE(app.leaf(), 0);
        // A screen reader finds the words of the page.
        auto *spoken = QAccessible::queryAccessibleInterface(app.page());
        QVERIFY(spoken && spoken->textInterface());
        QVERIFY(spoken->textInterface()->text(0, 20).startsWith("<0>"));
        const auto key = [&](Qt::Key k, Qt::KeyboardModifiers m = {}) { QTest::keyClick(app.window, k, m); };
        key(Qt::Key_Right);
        QTRY_COMPARE(app.leaf(), 2);
        key(Qt::Key_PageDown);
        QTRY_COMPARE(app.leaf(), 4);
        key(Qt::Key_Space);
        QTRY_COMPARE(app.leaf(), 6);
        key(Qt::Key_Space, Qt::ShiftModifier);
        QTRY_COMPARE(app.leaf(), 4);
        key(Qt::Key_PageUp);
        QTRY_COMPARE(app.leaf(), 2);
        key(Qt::Key_Left);
        QTRY_COMPARE(app.leaf(), 0);
        key(Qt::Key_Left);
        QTest::qWait(30);
        QCOMPARE(app.leaf(), 0);
        const int total = book->property("total").toInt();
        key(Qt::Key_End);
        QTRY_COMPARE(app.leaf(), (total - 1) / 2 * 2);
        key(Qt::Key_Right);
        QTest::qWait(30);
        QCOMPARE(app.leaf(), (total - 1) / 2 * 2);
        // Everything is read on the last page, also if nothing is turned after.
        QTRY_COMPARE(qRound(100 * book->property("share").toDouble()), 100);
        key(Qt::Key_Home);
        QTRY_COMPARE(app.leaf(), 0);
        key(Qt::Key_End, Qt::ControlModifier);
        QTRY_COMPARE(app.leaf(), (total - 1) / 2 * 2);
        key(Qt::Key_Home, Qt::ControlModifier);
        QTRY_COMPARE(app.leaf(), 0);

        // The edges of the paper, and a hold of the page.
        const auto spot = [&](double x, double y) { return book->mapToScene({book->width() * x, book->height() * y}).toPoint(); };
        QTest::mouseClick(app.window, Qt::LeftButton, {}, spot(0.97, 0.5));
        QTRY_COMPARE(app.leaf(), 2);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, spot(0.03, 0.5));
        QTRY_COMPARE(app.leaf(), 0);
        QTest::mousePress(app.window, Qt::LeftButton, {}, spot(0.985, 0.5));
        // Past the middle, so it turns however slowly this runs.
        for (double x = 0.95; x > 0.3; x -= 0.05)
            QTest::mouseMove(app.window, spot(x, 0.5));
        QTest::mouseRelease(app.window, Qt::LeftButton, {}, spot(0.3, 0.5));
        QTRY_COMPARE(app.leaf(), 2);

        // A finger anywhere on the text, and a resting one that selects.
        std::unique_ptr<QPointingDevice> screen(QTest::createTouchDevice());
        QTest::touchEvent(app.window, screen.get()).press(0, spot(0.7, 0.5));
        for (double x = 0.66; x > 0.2; x -= 0.04)
            QTest::touchEvent(app.window, screen.get()).move(0, spot(x, 0.5));
        QTest::touchEvent(app.window, screen.get()).release(0, spot(0.2, 0.5));
        QTRY_COMPARE(app.leaf(), 4);
        QVERIFY(book->property("selectedText").toString().isEmpty());
        QTest::touchEvent(app.window, screen.get()).press(0, spot(0.3, 0.5));
        QTRY_VERIFY(book->property("selectedText").toString().contains(QRegularExpression("\\w")));
        QTest::touchEvent(app.window, screen.get()).release(0, spot(0.3, 0.5));
        QVERIFY(!book->property("selectedText").toString().isEmpty());
        QCOMPARE(app.leaf(), 4);
        // Escape lets go of the text before it leaves the book.
        key(Qt::Key_Escape);
        QTRY_VERIFY(book->property("selectedText").toString().isEmpty());
        QVERIFY(app.find("book"));

        // One page for a notch, one for a sweep, however long.
        const auto wheel = [&](QPoint pixels, QPoint angle) {
            QWheelEvent event(spot(0.5, 0.5), app.window->mapToGlobal(spot(0.5, 0.5)), pixels, angle, Qt::NoButton, {}, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(app.window, &event);
        };
        QTest::qWait(200);
        wheel({}, {0, -120});
        QTRY_COMPARE(app.leaf(), 6);
        QTest::qWait(200);
        for (int i = 0; i < 30; ++i)
            wheel({0, -20}, {0, -37});
        QTest::qWait(250);
        QCOMPARE(app.leaf(), 8);
        for (int i = 0; i < 10; ++i)
            wheel({0, 20}, {0, 37});
        QTRY_COMPARE(app.leaf(), 6);

        // Along the slider.
        auto *slider = app.find("where");
        QTest::mouseClick(app.window, Qt::LeftButton, {}, slider->mapToScene({slider->width() / 2, slider->height() / 2}).toPoint());
        QTRY_VERIFY2(qAbs(app.leaf() - total / 2) <= 4, qPrintable(QString::number(app.leaf())));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // The first letter on the page stays on it, whatever is done to the window.
    void bookKeepsItsPlace() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Novel", 300)));
        auto *book = app.find("book");
        for (int i = 0; i < 9; ++i)
            QTest::keyClick(app.window, Qt::Key_Right);
        const double place = app.at();
        const QString top = app.words().left(30);
        QVERIFY(place > 6000);
        const auto shown = [&] {
            QTest::qWait(60);
            if (!QTest::qWaitFor([&] { return book->property("counted").toBool(); }, 5000) || app.at() != place)
                return false;
            return QTest::qWaitFor([&] {
                double from = 0, to = 0;
                auto *pages = book->findChild<Paginator *>();
                from = pages->from(app.leaf());
                to = pages->to(app.leaf() + book->property("sides").toInt() - 1);
                if (to <= 0)
                    to = pages->to(app.leaf());
                return from <= place && place < to && (app.words() + app.words(1)).contains(top.left(12));
            }, 2000);
        };
        for (const QSize &size : {QSize(900, 700), QSize(480, 674), QSize(1024, 600), QSize(420, 500), QSize(1300, 800)}) {
            app.window->resize(size);
            QVERIFY2(shown(), qPrintable(QString("%1 px").arg(size.width())));
        }
        QCOMPARE(app.words().left(30), top);
        for (int size : {46, 14, 22}) {
            app.window->setProperty("typeSize", size);
            QVERIFY2(shown(), qPrintable(QString("type %1").arg(size)));
        }
        for (double leading : {1.7, 1.2, 1.45}) {
            app.window->setProperty("leading", leading);
            QVERIFY(shown());
        }
        app.window->setProperty("panel", true);
        QVERIFY(shown());
        app.window->setProperty("panel", false);
        QVERIFY(shown());
        QMetaObject::invokeMethod(app.window, "chrome");
        QVERIFY(shown());
        QMetaObject::invokeMethod(app.window, "chrome");
        QVERIFY(shown());
        QCOMPARE(app.words().left(30), top);

        // Over to the long page and back, any number of times.
        for (int i = 0; i < 3; ++i) {
            QMetaObject::invokeMethod(app.window, "readAs", Q_ARG(QVariant, 0));
            QTRY_VERIFY(app.find("readerText")->property("length").toInt() > 0);
            QTest::qWait(120);
            QMetaObject::invokeMethod(app.window, "readAs", Q_ARG(QVariant, 1));
            QTRY_VERIFY(app.words().size() > 20);
            book = app.find("book");
            QTRY_VERIFY(book->property("counted").toBool());
            QTRY_COMPARE(app.at(), place);
        }
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // Out to the shelf and in again, also from another device and in the small panel.
    void bookShowsWhatWasSearchedFor() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Novel", 300)));
        QTest::keyClick(app.window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(app.window->activeFocusItem() && app.window->activeFocusItem()->property("text").isValid());
        for (const char letter : QByteArray("<432>"))
            QTest::keyClick(app.window, letter);
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_VERIFY((app.words() + app.words(1)).contains("<432>"));
        const auto hit = app.find("book")->property("hit").value<QJSValue>();
        QVERIFY(hit.isObject());
        QCOMPARE(hit.property("to").toInt() - hit.property("from").toInt(), 5);
        QTRY_VERIFY(app.find("book")->property("counted").toBool());
        // The arrow keys turn the pages again, and the mark is gone.
        const int leaf = app.leaf();
        QTRY_VERIFY(!app.window->findChild<QObject *>("finder")->property("visible").toBool());
        QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_COMPARE(app.leaf(), leaf + 2);
        QVERIFY(!app.find("book")->property("hit").value<QJSValue>().isObject());
        QCOMPARE(app.warnings, QStringList());
    }
    void bookIsPutBackAndTakenOut() {
        Stage app;
        QVERIFY(app.ready());
        const QString other = app.novel("Other", 80, "Another tale altogether about a ferry that never came");
        const QString path = app.novel("Novel", 300);
        QVERIFY(app.openNovel(other));
        const QVariant second = app.window->property("book");
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!app.window->property("book").toMap().size() && !app.window->property("paged").toBool());
        QVERIFY(app.openNovel(path));
        const QVariant first = app.window->property("book");
        const auto open = [&](const QVariant &row) { QMetaObject::invokeMethod(app.window, "openItem", Q_ARG(QVariant, row)); };
        for (int i = 0; i < 5; ++i)
            QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_COMPARE(app.leaf(), 10);
        const double place = app.at();
        QMetaObject::invokeMethod(app.window, "remember");
        const auto sent = QJsonDocument::fromJson(app.backend.get("pos" + path, "").toByteArray()).object();
        QVERIFY(sent["locator"].isObject());

        // Escape twice in a hurry, then the other book at once.
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTest::keyClick(app.window, Qt::Key_Escape);
        open(second);
        QTRY_VERIFY(app.words().contains("ferry"));
        QTRY_VERIFY(app.find("book")->property("counted").toBool());
        // The keys go to the book.
        QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_COMPARE(app.leaf(), 2);

        // The first one is where it was left.
        QTest::keyClick(app.window, Qt::Key_Escape);
        open(first);
        QTRY_VERIFY(app.words().contains("snow"));
        QTRY_COMPARE(app.leaf(), 10);
        QCOMPARE(app.at(), place);

        // Read from the start here, then on from where another device came to.
        QTest::keyClick(app.window, Qt::Key_Home, Qt::ControlModifier);
        QTRY_COMPARE(app.leaf(), 0);
        QTest::keyClick(app.window, Qt::Key_Escape);
        QVariantMap position{{"updated", QDateTime::currentMSecsSinceEpoch() + 1000}, {"locator", sent["locator"].toObject().toVariantMap()}};
        QMetaObject::invokeMethod(app.window, "applyPosition", Q_ARG(QVariant, first), Q_ARG(QVariant, position));
        open(first);
        QTRY_COMPARE(app.leaf(), 10);

        // A ribbon marks the page. A click on it takes it away.
        auto *book = app.find("book");
        const auto marks = [&] { return app.window->property("marks").value<QJSValue>().toVariant().toList().size(); };
        QMetaObject::invokeMethod(app.window, "markPage");
        QTRY_COMPARE(marks(), 1);
        QTRY_COMPARE(book->property("ribbon").toInt(), 0);
        auto *bound = book->property("body").value<QQuickItem *>();
        QVERIFY(bound);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, bound->mapToScene(bound->property("ribbonPlace").toRectF().center()).toPoint());
        QTRY_COMPARE(marks(), 0);
        QCOMPARE(app.leaf(), 10);

        // The small panel shows one page with the same first letter, and so does the
        // large window again.
        QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, true));
        QTRY_COMPARE(book->property("sides").toInt(), 1);
        QTRY_VERIFY(book->property("counted").toBool());
        QCOMPARE(book->property("at").toDouble(), place);
        QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, false));
        QTRY_COMPARE(book->property("sides").toInt(), 2);
        QTRY_COMPARE(app.leaf(), 10);
        QCOMPARE(app.at(), place);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void bookMarksWhatIsSelected() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Novel", 300)));
        auto *book = app.find("book");
        for (int i = 0; i < 6; ++i)
            QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_COMPARE(app.leaf(), 12);
        auto *print = app.page(1);
        QVERIFY(print);
        const auto spot = [&](int letter) {
            QRectF at;
            QMetaObject::invokeMethod(print, "positionToRectangle", Q_RETURN_ARG(QRectF, at), Q_ARG(int, letter));
            return print->mapToScene(at.center() + QPointF(1, 0)).toPoint();
        };
        const QString text = app.words(1);
        const int from = int(text.indexOf("snow")), to = int(text.indexOf("valley", from)) + 6;
        QVERIFY(from > 0 && to > from);
        QTest::mousePress(app.window, Qt::LeftButton, {}, spot(from));
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(app.window, spot(from + (to - from) * i / 8));
        QTest::mouseRelease(app.window, Qt::LeftButton, {}, spot(to));
        QCOMPARE(book->property("selectedText").toString(), text.mid(from, to - from));
        QCOMPARE(app.leaf(), 12);
        QTest::keyClick(app.window, Qt::Key_D, Qt::ControlModifier);
        const auto marks = [&] { return app.window->property("marks").value<QJSValue>().toVariant().toList(); };
        QTRY_COMPARE(marks().size(), 1);
        const auto mark = marks().first().toMap();
        const QVariant read = app.window->property("doc");
        const auto doc = (read.canConvert<QJSValue>() ? read.value<QJSValue>().toVariant() : read).toMap();
        QVERIFY(doc["chunks"].toList().size() > mark["page"].toInt());
        const QString part = doc["chunks"].toList().at(mark["page"].toInt()).toString();
        QCOMPARE(part.mid(mark["start"].toInt(), mark["end"].toInt() - mark["start"].toInt()), text.mid(from, to - from));
        QVERIFY(book->property("selectedText").toString().isEmpty());

        // A double click takes a word, and does not touch the interface.
        const bool bare = app.window->property("readingOnly").toBool();
        QTest::mouseDClick(app.window, Qt::LeftButton, {}, spot(from + 1));
        QCOMPARE(book->property("selectedText").toString(), QString("snow"));
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 60);
        QCOMPARE(app.window->property("readingOnly").toBool(), bare);
        // A click does, once it is known to be one.
        QTest::mouseClick(app.window, Qt::LeftButton, {}, spot(from + 1));
        QTRY_COMPARE(app.window->property("readingOnly").toBool(), !bare);
        QMetaObject::invokeMethod(app.window, "chrome");

        // To the highlight from elsewhere.
        QTest::keyClick(app.window, Qt::Key_Home);
        QTRY_COMPARE(app.leaf(), 0);
        QMetaObject::invokeMethod(app.window, "jumpTo", Q_ARG(QVariant, mark["page"]), Q_ARG(QVariant, mark["start"]), Q_ARG(QVariant, mark["offset"]));
        QTRY_COMPARE(app.leaf(), 12);
        QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_COMPARE(app.leaf(), 14);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void bookReadsFromRightToLeft() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Hebrew", 200, QString::fromUtf8("בראשית ברא אלהים את השמים ואת הארץ והארץ היתה תהו ובהו"))));
        auto *book = app.find("book");
        QVERIFY(book->property("rtl").toBool());
        QVERIFY(app.find("firstPage")->x() > app.find("secondPage")->x());
        QTest::keyClick(app.window, Qt::Key_Left);
        QTRY_COMPARE(app.leaf(), 2);
        QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_COMPARE(app.leaf(), 0);
        QTest::keyClick(app.window, Qt::Key_PageDown);
        QTRY_COMPARE(app.leaf(), 2);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, book->mapToScene({book->width() * 0.97, book->height() / 2}).toPoint());
        QTRY_COMPARE(app.leaf(), 0);
        // Left for the scrolling view, it has nothing more to lay out.
        QMetaObject::invokeMethod(app.window, "readAs", Q_ARG(QVariant, 0));
        QTRY_VERIFY(!app.find("book"));
        QTest::qWait(50);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // Highlights saved with an earlier reading of the same file.
    void highlightsFindTheirWordsAgain() {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQml\nimport \"qrc:/Bookiro/locator.js\" as Locator\nQtObject {\n"
                          "    readonly property var doc: ({ count: 2, chunks: [\"One two three four\", \"five six seven\"], hrefs: [\"a\", \"a\"] })\n"
                          "    readonly property var mark: ({ page: 0, start: 4, end: 13, locator: Locator.make(doc, 0, 4, 13) })\n"
                          "    readonly property bool good: Locator.fits(doc, mark)\n"
                          "    readonly property bool moved: Locator.fits(doc, Object.assign({}, mark, { start: 3, end: 12 }))\n"
                          "    readonly property var over: ({ page: 0, start: 14, end: 22, locator: Locator.make(doc, 0, 14, 22) })\n"
                          "    readonly property bool spans: Locator.fits(doc, over)\n"
                          "    readonly property string found: JSON.stringify(Locator.find(doc, over.locator))\n}", {});
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        QVERIFY(object->property("good").toBool());
        QVERIFY(!object->property("moved").toBool());
        QVERIFY(object->property("spans").toBool());
        QCOMPARE(object->property("found").toString(), QString("{\"page\":0,\"start\":14,\"end\":22}"));
    }

    void contentsComeUpFromTheBarePage() {
        Stage app;
        QVERIFY(app.ready());
        app.backend.run("scan", app.shelve("one", 1) + "/Book 0000.txt");
        QTRY_VERIFY_WITH_TIMEOUT(app.find("readerText")->property("length").toInt() > 0, 5000);
        auto *side = app.find("side");
        auto *shade = app.find("shade");
        QVERIFY(side && shade);
        QVERIFY(app.window->setProperty("panel", false));
        QVERIFY(QMetaObject::invokeMethod(app.window, "chrome"));
        QTest::keyClick(app.window, Qt::Key_T, Qt::ControlModifier);
        QTRY_VERIFY(side->isVisible());
        // Hidden with the rest of the interface, it leaves no shade behind.
        QVERIFY(QMetaObject::invokeMethod(app.window, "chrome"));
        QTRY_VERIFY(!side->isVisible());
        app.window->resize(480, 674);
        QTRY_COMPARE(app.window->width(), 480);
        QVERIFY(!shade->isVisible());
        // In a narrow reader a finger can still reach the search.
        QVERIFY(QMetaObject::invokeMethod(app.window, "chrome"));
        QVERIFY(app.find("find"));
        QTRY_VERIFY(app.find("find")->isVisible());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void shelfKeepsItsPlace() {
        Stage app;
        QVERIFY(app.ready());
        app.backend.run("scan", app.shelve("many", 80));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 80, 10000);
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        auto *shelf = app.find("shelf");
        QTRY_VERIFY(shelf->hasActiveFocus());
        QTRY_COMPARE(shelf->property("count").toInt(), 80);
        QVERIFY(shelf->setProperty("currentIndex", 40));
        QTRY_VERIFY(shelf->property("contentY").toDouble() > 500);
        QTest::qWait(400);
        const double top = shelf->property("contentY").toDouble();
        app.backend.remove(app.backend.library().at(40).toMap()["key"].toString());
        QTRY_COMPARE(shelf->property("count").toInt(), 79);
        QTest::qWait(400);
        QCOMPARE(shelf->property("currentIndex").toInt(), 40);
        QVERIFY2(qAbs(shelf->property("contentY").toDouble() - top) < 5, qPrintable(QString::number(shelf->property("contentY").toDouble())));

        // The arrows still walk the shelf after a visit to a book.
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(app.find("readerText")->property("length").toInt() > 0, 5000);
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(shelf->isVisible());
        QTest::keyClick(app.window, Qt::Key_Right);
        QCOMPARE(shelf->property("currentIndex").toInt(), 41);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void longPressAsksUnderTheFinger() {
        Stage app;
        QVERIFY(app.ready());
        app.backend.run("scan", app.shelve("few", 3));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 3, 5000);
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        QCursor::setPos(app.window->mapToGlobal(QPoint(20, 20)));
        QTest::qWait(150);
        const QPoint finger(620, 300);
        std::unique_ptr<QPointingDevice> screen(QTest::createTouchDevice());
        QTest::touchEvent(app.window, screen.get()).press(0, finger);
        QObject *menu = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((menu = app.window->findChild<QObject *>("itemMenu")) && menu->property("visible").toBool(), 2000);
        QTest::touchEvent(app.window, screen.get()).release(0, finger);
        const QPointF at(menu->property("x").toDouble(), menu->property("y").toDouble());
        auto *over = menu->property("parent").value<QQuickItem *>();
        const QPointF shown = over->mapToScene(at);
        QVERIFY2((shown - finger).manhattanLength() < 60, qPrintable(QString("%1,%2").arg(shown.x()).arg(shown.y())));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void dialogsFitAndAct() {
        Stage app;
        QVERIFY(app.ready());
        // A paused torrent can be dropped in every layout.
        QVERIFY(app.window->setProperty("pending", QStringList{"magnet:?xt=urn:btih:0000", "magnet:?xt=urn:btih:1111"}));
        auto *jobs = app.window->findChild<QObject *>("jobs");
        QVERIFY(jobs && QMetaObject::invokeMethod(jobs, "open"));
        QTRY_VERIFY(jobs->property("opened").toBool());
        auto *drop = item(app.window->contentItem(), "dropTransfer");
        QVERIFY(drop && drop->isVisible());
        QTest::mouseClick(app.window, Qt::LeftButton, {}, drop->mapToScene({drop->width() / 2, drop->height() / 2}).toPoint());
        QTRY_COMPARE(app.window->property("pending").toList().size(), 1);
        QVERIFY(app.window->setProperty("pending", QStringList{}));
        QVERIFY(QMetaObject::invokeMethod(jobs, "close"));
        QTRY_VERIFY(!jobs->property("visible").toBool());

        auto *help = app.window->findChild<QObject *>("help");
        app.window->setMinimumSize({360, 460});
        app.window->resize(360, 500);
        QTRY_COMPARE(app.window->height(), 500);
        QVERIFY(QMetaObject::invokeMethod(help, "open"));
        QTRY_VERIFY(help->property("opened").toBool());
        QVERIFY(help->property("y").toDouble() >= 0);
        QVERIFY(help->property("height").toDouble() <= 500);
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void waveformShowsTheSoundAndIsKept() {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg is not installed");
        QTemporaryDir dir;
        const QString path = dir.filePath("A - b's [1], 100%: æ.wav");
        QVERIFY(writeTone(path, {{3, 1}, {2, 0}, {5, 0.1}}));
        const auto read = [&](Waveform &wave) {
            wave.setProperty("patience", 0);
            wave.setSource(QUrl::fromLocalFile(path));
            return QTest::qWaitFor([&] { return !wave.busy(); }, 10000);
        };
        Waveform first;
        QVERIFY(read(first));
        QVERIFY(first.ready());
        QVERIFY2(std::abs(first.size() - 100) <= 1, qPrintable(QString::number(first.size())));
        // A sine is worth its peak divided by the square root of two.
        QVERIFY(std::abs(first.level(500, 2500) - 0.69) < 0.03);
        QCOMPARE(first.level(3300, 4700), 0.0);
        QVERIFY(std::abs(first.level(5500, 9500) - 0.069) < 0.01);
        QCOMPARE(first.level(20000, 30000), 0.0);

        // The next time it comes from the cache, without ffmpeg and at once.
        const QString kept = Waveform::cacheFile(path);
        QVERIFY(QFileInfo(kept).size() < 200);
        {
            FakeFfmpeg none;
            Waveform again;
            again.setSource(QUrl::fromLocalFile(path));
            QVERIFY(again.ready() && !again.busy());
            QCOMPARE(again.level(0, 10000), first.level(0, 10000));
        }
        // A damaged copy is made again, and a file that changed has its own.
        QVERIFY(write(kept, "not a waveform"));
        Waveform repaired;
        QVERIFY(read(repaired));
        QCOMPARE(repaired.size(), first.size());
        QVERIFY(writeTone(path, {{4, 0.5}}));
        QVERIFY(Waveform::cacheFile(path) != kept);
        Waveform changed;
        QVERIFY(read(changed));
        QVERIFY(std::abs(changed.size() - 40) <= 1);
    }

    void waveformStaysPlainWithoutAnAnswer() {
        QTemporaryDir dir;
        const auto settle = [](Waveform &wave) { return QTest::qWaitFor([&] { return !wave.busy(); }, 10000); };
        // Not on this computer: ffmpeg is never asked.
        {
            FakeFfmpeg fake("echo x >> \"$here/calls\"\n");
            Waveform wave;
            wave.setProperty("patience", 0);
            for (const char *url : {"https://example.org/episode.mp3", "", "file:///nowhere/at/all.mp3"}) {
                wave.setSource(QUrl(url));
                QVERIFY(!wave.busy() && !wave.ready());
            }
            QTest::qWait(50);
            QVERIFY(!QFile::exists(fake.dir.filePath("calls")));
        }
        const QString path = dir.filePath("Talk.wav");
        QVERIFY(writeTone(path, {{1, 1}}));
        const auto tryOne = [&](Waveform &wave) {
            wave.setProperty("patience", 0);
            wave.setSource(QUrl::fromLocalFile(path));
            return settle(wave);
        };
        {
            FakeFfmpeg none;
            Waveform wave;
            QVERIFY(tryOne(wave));
            QVERIFY(!wave.ready());
        }
        {
            FakeFfmpeg broken("exit 1\n");
            Waveform wave;
            QVERIFY(tryOne(wave));
            QVERIFY(!wave.ready());
        }
        // Half an answer is shown but not kept.
        {
            FakeFfmpeg half("head -c 800 /dev/zero\nexit 1\n");
            Waveform wave;
            QVERIFY(tryOne(wave));
            QVERIFY(wave.ready());
            QVERIFY(!QFile::exists(Waveform::cacheFile(path)));
        }
        // Another file is opened: the first analysis ends right away.
        {
            FakeFfmpeg slow("echo $$ > \"$here/pid\"\nexec sleep 60\n");
            Waveform wave;
            wave.setProperty("patience", 0);
            wave.setSource(QUrl::fromLocalFile(path));
            int pid = 0;
            QTRY_VERIFY((pid = pidIn(slow.dir.filePath("pid"))) > 0);
            QVERIFY(alive(pid));
            wave.setSource(QUrl());
            QVERIFY(!alive(pid) && !wave.busy());
        }
    }

    void playbackGraphicsRestUnlessSomethingPlays() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.window->setProperty("muteForTest", true));
        QVERIFY(!app.find("barSeek"));
        const QString path = app.dir.filePath("Talk.wav");
        QVERIFY(writeTone(path, {{60, 0.8}, {60, 0.2}}));
        app.backend.run("scan", path);
        QTRY_COMPARE_WITH_TIMEOUT(app.window->property("playState").toString(), QString("Playing"), 10000);
        auto *dialog = app.window->findChild<QObject *>("nowPlaying");
        if (dialog->property("visible").toBool())
            QMetaObject::invokeMethod(dialog, "close");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(app.find("barSeek"));
        const auto voices = [](QQuickItem *in) {
            QList<Voice *> found;
            std::function<void(QQuickItem *)> walk = [&](QQuickItem *at) {
                if (auto *voice = qobject_cast<Voice *>(at))
                    found << voice;
                for (auto *child : at->childItems())
                    walk(child);
            };
            walk(in);
            return found;
        };
        const auto live = [&] {
            const auto all = voices(app.window->contentItem());
            return std::count_if(all.begin(), all.end(), [](Voice *voice) { return voice->live(); });
        };
        QTRY_COMPARE(live(), 1);
        // The bars follow the sound itself: a 440 Hz tone is low and middle.
        auto *voice = voices(app.window->contentItem()).constFirst();
        for (auto *one : voices(app.window->contentItem()))
            if (one->live())
                voice = one;
        QTRY_VERIFY(voice->low() > 0.5 && voice->middle() > 0.5);

        // Long past the opening of the window and the player: with the sound
        // paused, not one frame is drawn.
        const auto still = [&] {
            QTest::qWait(700);
            QSignalSpy frames(app.window, &QQuickWindow::afterRendering);
            QTest::qWait(600);
            return frames.size();
        };
        QVERIFY(QMetaObject::invokeMethod(app.window, "playPause"));
        QTRY_COMPARE(app.window->property("playState").toString(), QString("Paused"));
        QTRY_COMPARE(live(), 0);
        QCOMPARE(still(), 0);

        // Playing, only the edge of the played part moves over the painted row.
        QVERIFY(QMetaObject::invokeMethod(app.window, "playPause"));
        QTRY_COMPARE(live(), 1);
        auto *wave = app.window->property("wave").value<Waveform *>();
        QVERIFY(wave);
        QTRY_VERIFY_WITH_TIMEOUT(!wave->busy(), 10000);
        QTest::qWait(300);
        WaveItem *row = nullptr;
        for (auto *child : app.find("barSeek")->property("background").value<QQuickItem *>()->childItems())
            if (!row)
                row = qobject_cast<WaveItem *>(child);
        QVERIFY(row && row->paints > 0);
        const int painted = row->paints;
        const double before = app.window->property("mediaPosition").toDouble();
        QTRY_VERIFY(app.window->property("mediaPosition").toDouble() > before + 1000);
        QCOMPARE(row->paints, painted);

        // Switched off, it rests though the sound goes on.
        QVERIFY(app.window->setProperty("motion", 0));
        QCOMPARE(live(), 0);
        QVERIFY(app.window->setProperty("motion", 1));
        QCOMPARE(live(), 1);
        // One mark at a time: the large view covers the bar.
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_COMPARE(live(), 1);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_COMPARE(live(), 1);
        app.window->hide();
        QTRY_COMPARE(live(), 0);
        QCOMPARE(app.window->property("playState").toString(), QString("Playing"));
        app.window->show();
        QTRY_COMPARE(live(), 1);
        QVERIFY(app.window->setProperty("motion", -1));
        QVERIFY(QMetaObject::invokeMethod(app.window, "closePlayer"));
        QTRY_VERIFY(!app.find("barSeek"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void seekingWorksWithKeysAndPointer() {
        // Without a waveform the row must still do its job.
        FakeFfmpeg broken("exit 1\n");
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.window->setProperty("muteForTest", true));
        const QString path = app.dir.filePath("Talk.wav");
        QVERIFY(writeTone(path, {{200, 0.5}}));
        QVariantMap row{{"key", path}, {"title", "Talk"}, {"author", ""}, {"kind", 1}, {"path", path}};
        QVERIFY(QMetaObject::invokeMethod(app.window, "openItem", Q_ARG(QVariant, QVariant(row))));
        const auto at = [&] { return app.window->property("mediaPosition").toDouble(); };
        QTRY_VERIFY_WITH_TIMEOUT(app.window->property("mediaDuration").toDouble() > 190000, 10000);
        QTRY_VERIFY(at() > 0);
        QTRY_VERIFY(!app.window->property("wave").value<Waveform *>()->busy());
        QVERIFY(!app.window->property("wave").value<Waveform *>()->ready());
        QVERIFY(QMetaObject::invokeMethod(app.window, "playPause"));
        auto *dialog = app.window->findChild<QObject *>("nowPlaying");
        if (dialog->property("visible").toBool())
            QMetaObject::invokeMethod(dialog, "close");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        auto *bar = app.find("barSeek");
        QVERIFY(bar);
        QTRY_VERIFY(bar->isEnabled());
        const double jump = app.window->property("jump").toDouble() * 1000;
        QVERIFY(QMetaObject::invokeMethod(bar, "forceActiveFocus"));
        QTest::keyClick(app.window, Qt::Key_Home);
        QTRY_COMPARE(at(), 0.0);
        QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_VERIFY(std::abs(at() - jump) < 500);
        QTest::keyClick(app.window, Qt::Key_Left);
        QTRY_VERIFY(at() < 500);
        QTest::keyClick(app.window, Qt::Key_End);
        QTRY_VERIFY(std::abs(at() - 195000) < 1000);

        // A drag moves the sound once, when it is let go.
        const auto spot = [&](double share) { return bar->mapToScene({bar->width() * share, bar->height() / 2}).toPoint(); };
        const double before = at();
        QTest::mousePress(app.window, Qt::LeftButton, {}, spot(0.2));
        QTest::mouseMove(app.window, spot(0.4));
        QTest::mouseMove(app.window, spot(0.5));
        QCOMPARE(at(), before);
        QTest::mouseRelease(app.window, Qt::LeftButton, {}, spot(0.5));
        QTRY_VERIFY2(std::abs(at() - 100000) < 3000, qPrintable(QString::number(at())));
        QVERIFY(QMetaObject::invokeMethod(app.window, "closePlayer"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void nowPlayingFitsEveryWindow() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.window->setProperty("muteForTest", true));
        const QString path = app.dir.filePath("Talk.wav");
        QVERIFY(writeTone(path, {{1500, 0.5}}));
        const QString title = "A rather long title for a book that somebody will surely write one day, in two volumes";
        QVariantMap row{{"key", path}, {"title", title}, {"author", "Somebody With a Name"}, {"kind", 1}, {"path", path}};
        QVERIFY(QMetaObject::invokeMethod(app.window, "openItem", Q_ARG(QVariant, QVariant(row))));
        QTRY_VERIFY_WITH_TIMEOUT(app.window->property("mediaDuration").toDouble() > 1400000, 10000);
        QVERIFY(QMetaObject::invokeMethod(app.window, "playPause"));
        auto *dialog = app.window->findChild<QObject *>("nowPlaying");
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        for (const bool chaptered : {false, true}) {
            // Twenty-five minutes in one piece are shown ten at a time.
            if (chaptered) {
                QVariantList chapters;
                for (int i = 0; i < 5; ++i)
                    chapters << QVariantMap{{"ms", i * 300000}, {"name", title}};
                QVERIFY(app.window->setProperty("chapters", chapters));
                QVERIFY(app.window->setProperty("audioMarks", QVariantList{1000, 400000}));
            }
            for (const QSize size : {QSize(400, 460), QSize(480, 540), QSize(480, 674), QSize(860, 560), QSize(860, 680), QSize(860, 700), QSize(960, 740), QSize(1300, 820), QSize(1440, 900)}) {
                app.window->resize(size);
                QTRY_COMPARE(app.window->size(), size);
                QTest::qWait(80);
                auto *words = app.find("words");
                auto *about = app.find("about");
                QVERIFY(words && about);
                const QString report = QString("%1x%2 %3: %4 + %5 in %6").arg(size.width()).arg(size.height()).arg(chaptered).arg(words->y()).arg(words->height()).arg(about->height());
                QVERIFY2(words->y() >= 0 && words->y() + words->height() <= about->height() + 1, qPrintable(report));
                auto *close = app.find("closeUp");
                QCOMPARE(close->isVisible(), size.height() >= 540);
                QCOMPARE(close->property("to").toDouble() - close->property("from").toDouble() < 600001, true);
            }
        }
        QVERIFY(QMetaObject::invokeMethod(app.window, "closePlayer"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void coverColorsLeaveTheTextReadable() {
        struct Look { QColor ground, ink, accent; };
        const QList<Look> looks{{"#0c0c0c", "#e8e8e8", "#beff3c"}, {"#fafafa", "#202020", "#2f5d00"}, {"#eff1f5", "#4c4f69", "#1e66f5"}, {"#2e3440", "#d8dee9", "#88c0d0"}};
        const auto dim = [](const QColor &back, const QColor &ink) {
            return QColor::fromRgbF(back.redF() * 0.32 + ink.redF() * 0.68, back.greenF() * 0.32 + ink.greenF() * 0.68, back.blueF() * 0.32 + ink.blueF() * 0.68);
        };
        for (const Look &look : looks) {
            const auto holds = [&](const QColor &back, const QColor &front, const QColor &plain, double need) {
                return CoverTint::contrast(back, front) >= std::min(need, CoverTint::contrast(look.ground, plain) * 0.95) - 0.05;
            };
            int tinted = 0;
            for (int hue = 0; hue < 360; hue += 20) {
                for (int value : {40, 140, 255}) {
                    QImage cover(60, 60, QImage::Format_RGB32);
                    cover.fill(QColor::fromHsv(hue, 220, value));
                    const QColor back = CoverTint::wash(cover, look.ground, look.ink, look.accent);
                    tinted += back != look.ground;
                    QVERIFY(holds(back, look.ink, look.ink, 7));
                    QVERIFY(holds(back, dim(back, look.ink), dim(look.ground, look.ink), 4.5));
                    QVERIFY(holds(back, look.accent, look.accent, 4.5));
                }
            }
            QVERIFY2(tinted > 0, qPrintable(look.ground.name()));
        }
        QCOMPARE(CoverTint::wash(QVariant(), "#0c0c0c", "#ffffff", "#beff3c"), QColor("#0c0c0c"));
    }

    void warmingUpKeepsOutOfTheWay() {
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("motion", 1);
        auto *warmth = app.find("warmth");
        QVERIFY(warmth);
        // Nothing on the shelf, so nothing to make ready.
        QCOMPARE(warmth->property("wanted").toBool(), false);
        app.window->setProperty("bookMode", 1);
        // A folder is put on the shelf, and none of it is opened.
        app.backend.run("scan", app.shelve("Shelf", 3));
        QTRY_VERIFY(warmth->property("wanted").toBool());
        // The tests have no graphics chip. It is let on that there is one.
        warmth->setProperty("canDraw", true);
        const auto working = [&] { return warmth->property("working").toBool(); };
        // It waits as long as someone is at it, whether or not anything new is drawn.
        for (int i = 0; i < 16; ++i) {
            QTest::mouseMove(app.window, QPoint(700 + i, 400));
            QTest::qWait(100);
            QVERIFY(!working());
        }
        QTRY_VERIFY(working());
        QTest::keyClick(app.window, Qt::Key_Shift);
        QVERIFY(!working());
        QCOMPARE(warmth->property("done").toBool(), false);
        // A book opened before its turn came puts an end to it, also back on the shelf.
        QMetaObject::invokeMethod(app.window, "openItem", Q_ARG(QVariant, app.backend.library().first()));
        QCOMPARE(warmth->property("wanted").toBool(), false);
        QTRY_VERIFY(!app.words().isEmpty());
        QTest::qWait(1400);
        QVERIFY(!working());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(app.window->property("book").isNull() || !app.window->property("book").toMap().size());
        QCOMPARE(warmth->property("wanted").toBool(), false);
        QCOMPARE(app.warnings, QStringList());
    }
    void warmingUpIsSkippedWhereNothingMoves() {
        QQmlEngine engine;
        engine.addImportPath("qrc:/");
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import Bookiro
            Window {
                width: 400; height: 300; visible: true
                readonly property bool able: warmth.able
                readonly property bool busy: body.busy
                readonly property string pages: JSON.stringify(body.pageRects)
                property alias body: body
                Item {
                    id: stage
                    anchors.fill: parent
                    BookWarmth { id: warmth; stage: stage }
                    BookBody { id: body; anchors.fill: parent; stage: stage }
                }
            }
        )", QUrl());
        std::unique_ptr<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(qobject_cast<QWindow *>(window.get())));
        // The tests draw without a graphics chip, so there is nothing to make ready.
        QCOMPARE(window->property("able").toBool(), false);
        // A book held half open is whole again, with its text in the same place.
        auto *body = window->property("body").value<QObject *>();
        const QString before = window->property("pages").toString();
        QMetaObject::invokeMethod(body, "hold", Q_ARG(QVariant, 0.4));
        QCOMPARE(window->property("busy").toBool(), true);
        QCOMPARE(window->property("pages").toString(), before);
        QMetaObject::invokeMethod(body, "finish");
        QCOMPARE(window->property("busy").toBool(), false);
        QCOMPARE(body->property("t").toReal(), 1.0);
        QCOMPARE(window->property("pages").toString(), before);
    }
    void theBookFramesTheTextAndNeverMovesIt() {
        QQmlEngine engine;
        engine.addImportPath("qrc:/");
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors) warnings << error.toString();
        });
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import Bookiro
            Item {
                id: scene
                width: 1230; height: 850
                property int opens: 0
                property int closes: 0
                property int dones: 0
                property alias body: body
                BookBody {
                    id: body
                    anchors.fill: parent
                    stage: scene
                    onOpened: scene.opens++
                    onClosed: scene.closes++
                }
                Item {
                    clip: true
                    width: 300; height: 200
                    Item { y: 20; width: 100; height: 146; property bool large: true; property var row: ({ key: "seen" }) }
                    Item { y: 190; width: 100; height: 146; property bool large: true; property var row: ({ key: "below" }) }
                }
                function text() { return JSON.stringify(body.pageRects); }
                // Every line inside its page, every page inside the book, no two overlapping.
                function sound() {
                    let left = body.mirrored ? body.pages.slice().reverse() : body.pages;
                    for (let i = 0; i < left.length; ++i) {
                        const page = left[i];
                        if (page.x < 0 || page.y < 0 || page.right > width || page.bottom > height || page.x !== Math.round(page.x))
                            return "page " + i + " " + page;
                        if (i && page.x !== left[i - 1].right)
                            return "gap";
                    }
                    for (let i = 0; i < body.pages.length; ++i) {
                        const page = body.pages[i], words = body.pageRects[i];
                        if (words.x < page.x + 16 || words.right > page.right - 16 || words.y < page.y || words.bottom > page.bottom || words.width > body.measure)
                            return "text " + i + " " + words + " in " + page;
                        const ribbon = body.ribbonPlace;
                        if (ribbon.x < words.right && ribbon.right > words.x && ribbon.bottom > words.y)
                            return "ribbon " + ribbon + " on " + words;
                    }
                    return "";
                }
            }
        )", QUrl());
        std::unique_ptr<QObject> scene(component.create());
        QVERIFY2(scene, qPrintable(component.errorString()));
        auto *body = scene->property("body").value<QObject *>();
        const auto ask = [&](const char *function) {
            QVariant answer;
            QMetaObject::invokeMethod(scene.get(), function, Q_RETURN_ARG(QVariant, answer));
            return answer.toString();
        };
        for (const QSize size : {QSize(1230, 850), QSize(2600, 900), QSize(960, 620), QSize(480, 560), QSize(340, 300)}) {
            scene->setProperty("width", size.width());
            scene->setProperty("height", size.height());
            for (int mode = 0; mode < 16; ++mode) {
                body->setProperty("mirrored", bool(mode & 1));
                body->setProperty("quiet", bool(mode & 2));
                body->setProperty("slim", bool(mode & 4));
                body->setProperty("spread", (mode & 8) && body->property("canSpread").toBool());
                QCOMPARE(ask("sound"), QString());
                // Reading on changes the edges and nothing else.
                body->setProperty("share", 0.0);
                const QString before = ask("text");
                body->setProperty("share", 1.0);
                QCOMPARE(ask("text"), before);
            }
        }
        // The ribbon stands out from every page colour, whatever the cover.
        for (const char *paper : {"#0c0d0c", "#f6ead0", "#fafafa", "#181a1e"}) {
            for (const char *dye : {"#d8c020", "#30c050", "#2030a0", "#a02010", "#f8f8f8", "#000000"}) {
                body->setProperty("paper", QColor(paper));
                body->setProperty("dye", QColor(dye));
                QVERIFY2(CoverTint::contrast(body->property("silk").value<QColor>(), QColor(paper)) >= 3, qPrintable(QString("%1 on %2").arg(dye, paper)));
            }
        }
        body->setProperty("quiet", false);
        body->setProperty("slim", false);
        scene->setProperty("width", 1230);
        scene->setProperty("height", 850);
        QVERIFY(body->property("canSpread").toBool());
        scene->setProperty("width", 700);
        QVERIFY(!body->property("canSpread").toBool());

        // Without a graphics chip it opens and closes at once, and says so once.
        QQmlExpression open(qmlContext(scene.get()), scene.get(), "body.open(Qt.rect(0, 0, 100, 146), { key: 'seen' }); body.busy");
        QCOMPARE(open.evaluate().toBool(), false);
        QCOMPARE(scene->property("opens").toInt(), 1);
        QQmlExpression close(qmlContext(scene.get()), scene.get(), "body.close(() => { dones++; }, true); body.finish(); dones * 10 + closes");
        QCOMPARE(close.evaluate().toInt(), 11);
        // A cover that is scrolled away is nowhere to fly to.
        QQmlExpression find(qmlContext(scene.get()), scene.get(), "[body.find('seen').width, body.find('below').width, body.find('none').width].join()");
        QCOMPARE(find.evaluate().toString(), QString("100,0,0"));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void bindingTakesTheColorOfTheCover() {
        QTemporaryDir directory;
        QImage red(300, 440, QImage::Format_RGB32);
        red.fill(QColor("#a02010"));
        QVERIFY(red.save(directory.filePath("red.png")));
        CoverTint tint;
        QSignalSpy toned(&tint, &CoverTint::toned);
        tint.ask(QUrl::fromLocalFile(directory.filePath("missing.png")));
        tint.ask(QUrl("https://example.org/cover.png"));
        tint.ask(QUrl::fromLocalFile(directory.filePath("red.png")));
        QTRY_COMPARE(toned.count(), 1);
        QCOMPARE(toned[0][1].value<QColor>().name(), QString("#a02010"));
    }

    void restingMarkIsTheLogo() {
        QQmlApplicationEngine engine;
        engine.loadData(R"QML(import QtQuick
Window {
    visible: true
    width: 240; height: 244
    color: "black"
    QtObject {
        id: app
        property color lime: "white"
        property bool moving: true
        property var player: QtObject { property bool playing: false }
    }
    LiveMark { app: app; anchors.fill: parent }
})QML", QUrl("qrc:/Bookiro/Try.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        const QImage drawn = window->grabWindow().convertToFormat(QImage::Format_RGB32);
        const QImage logo = QImage(":/mark.png").copy(140, 130, 240, 244);
        QCOMPARE(drawn.size(), logo.size());
        int off = 0;
        for (int y = 0; y < logo.height(); ++y)
            for (int x = 0; x < logo.width(); ++x)
                off += std::abs(qAlpha(logo.pixel(x, y)) - qRed(drawn.pixel(x, y))) > 128;
        // Rounded ends and half pixels, not another drawing.
        QVERIFY2(off < 240 * 244 * 0.005, qPrintable(QString::number(off)));

        // Without the live bars nothing is left where they were, or a quiet
        // voice could never show.
        const std::function<void(QQuickItem *)> clear = [&](QQuickItem *at) {
            if (at->objectName() == "liveBar")
                at->setVisible(false);
            for (auto *child : at->childItems())
                clear(child);
        };
        clear(window->contentItem());
        const QImage book = window->grabWindow().convertToFormat(QImage::Format_RGB32);
        for (const QPoint at : {QPoint(90, 128), QPoint(118, 128), QPoint(145, 128), QPoint(145, 80)})
            QVERIFY(qRed(book.pixel(at)) < 8);
        QVERIFY(qRed(book.pixel(180, 128)) > 200);
        // The tip of the page just above the bars is part of the book.
        QVERIFY(qRed(book.pixel(113, 69)) > 200);
    }

    void noNameHidesAnother() {
        // An id wins over a property of the same name, in silence: a timer called
        // line once turned every thin line in the app black.
        const QDir folder(":/Bookiro");
        const auto files = folder.entryList({"*.qml"});
        QVERIFY(files.contains("Main.qml"));
        static const QRegularExpression ids("(?:^|[{;])\\s*id:\\s*(\\w+)", QRegularExpression::MultilineOption);
        static const QRegularExpression own("^    (?:readonly |required |default )*property (?!alias)[\\w.<>]+ (\\w+)", QRegularExpression::MultilineOption);
        for (const auto &name : files) {
            QFile file(folder.filePath(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto source = QString::fromUtf8(file.readAll());
            QSet<QString> properties;
            for (auto it = own.globalMatch(source); it.hasNext();) properties << it.next().captured(1);
            for (auto it = ids.globalMatch(source); it.hasNext();) {
                const auto id = it.next().captured(1);
                QVERIFY2(!properties.contains(id), qPrintable(name + ": " + id));
            }
            if (name == "Main.qml") QVERIFY(properties.contains("line") && properties.size() > 50);
        }
    }

    void introductionIsTouchable() {
        // A book and five working miniatures. Trying them changes nothing real, and the
        // whole thing exists only while it is on screen.
        Stage app;
        QVERIFY(app.ready());
        auto *welcome = app.window->findChild<QObject *>("welcome");
        QVERIFY(welcome);
        QVERIFY(!welcome->property("item").value<QObject *>());
        app.backend.save("welcomeSeen", 0);
        const auto open = [&]() -> QObject * {
            QMetaObject::invokeMethod(welcome, "open");
            auto *sheet = welcome->property("item").value<QObject *>();
            return sheet && QTest::qWaitFor([&] { return sheet->property("opened").toBool(); }) ? sheet : nullptr;
        };
        const auto gone = [&] { return !welcome->property("item").value<QObject *>(); };
        const auto part = [&](const char *name) { return item(app.window->contentItem(), QString::fromLatin1(name)); };
        const auto at = [&](const char *name, double x = 0.5, double y = 0.5) {
            auto *it = part(name);
            return it ? it->mapToScene({it->width() * x, it->height() * y}).toPoint() : QPoint();
        };
        const auto click = [&](const char *name) { QTest::mouseClick(app.window, Qt::LeftButton, {}, at(name)); };
        // The scene a control sits in: the nearest parent that knows "playing".
        const auto scene = [&](const char *name) -> QQuickItem * {
            auto *it = part(name);
            while (it && !it->property("playing").isValid())
                it = it->parentItem();
            return it;
        };

        // Every size the window allows, in both directions, with the picture
        // and the buttons inside the sheet.
        for (const QSize size : {QSize(1300, 800), QSize(720, 500), QSize(480, 674), QSize(400, 460)}) {
            for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
                QGuiApplication::setLayoutDirection(direction);
                const auto reset = qScopeGuard([] { QGuiApplication::setLayoutDirection(Qt::LeftToRight); });
                app.window->resize(size);
                QTRY_COMPARE(app.window->size(), size);
                auto *sheet = open();
                QVERIFY(sheet);
                QVERIFY(sheet->setProperty("still", true));
                const QRectF room(sheet->property("x").toDouble(), sheet->property("y").toDouble(), sheet->property("width").toDouble(),
                                  sheet->property("height").toDouble());
                QVERIFY(QRectF({0, 0}, QSizeF(size)).contains(room));
                const QList<QByteArrayList> scenes{{"welcomeLeaf"},
                                                   {"welcomePage", "welcomeBigger", "welcomePaper3"},
                                                   {"welcomeKind1", "welcomeWave", "welcomePlay", "welcomeNap"},
                                                   {"welcomeShrink"},
                                                   {"welcomePlace0", "welcomePlace1"},
                                                   {"welcome_files", "welcome_folder", "welcome_podcast", "welcomeColors1"}};
                for (int i = 0; i < scenes.size(); ++i) {
                    if (i)
                        QTest::keyClick(app.window, Qt::Key_PageDown);
                    QCOMPARE(sheet->property("index").toInt(), i);
                    for (const auto &name : scenes[i]) {
                        QTRY_VERIFY2(part(name) && part(name)->isEnabled(), name);
                        const auto inside = [&] {
                            return room.contains(part(name)->mapRectToScene({0, 0, part(name)->width(), part(name)->height()}));
                        };
                        QTRY_VERIFY2(inside(), qPrintable(QString("%1 at %2x%3").arg(name).arg(size.width()).arg(size.height())));
                    }
                    for (const char *name : {"welcomeNext", "welcomeTab0", "welcomeTab5"})
                        QVERIFY(room.contains(part(name)->mapRectToScene({0, 0, part(name)->width(), part(name)->height()})));
                }
                QTest::keyClick(app.window, Qt::Key_Escape);
                QTRY_VERIFY(gone());
            }
        }
        QCOMPARE(app.backend.get("welcomeSeen", 0).toInt(), 1);

        app.window->resize(1300, 800);
        QTRY_COMPARE(app.window->width(), 1300);
        auto *sheet = open();
        QVERIFY(sheet);
        // The demonstration must not move what a test measures.
        QVERIFY(sheet->setProperty("still", true));

        // The book is the reader itself: turned with the keys, a click near the edge
        // and a click on the text, and it stops at either end.
        QTRY_VERIFY(part("welcomeLeaf") && part("welcomeTale"));
        auto *tale = part("welcomeTale");
        QTRY_VERIFY(tale->property("counted").toBool());
        QTRY_VERIFY(!part("welcomeCover")->isVisible());
        QTRY_COMPARE(tale->property("part").toInt(), 0);
        QVERIFY(tale->property("spread").toBool());
        // A chapter for each opening: the picture to the left and the words to the right.
        QCOMPARE(tale->property("total").toInt(), 8);
        part("welcomeLeaf")->forceActiveFocus();
        QTest::keyClick(app.window, Qt::Key_Left);
        QCOMPARE(tale->property("part").toInt(), 0);
        QTest::keyClick(app.window, Qt::Key_Right);
        QCOMPARE(tale->property("part").toInt(), 1);
        QCOMPARE(tale->property("opening").toInt() / 65536, 1);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, at("welcomeTale", 0.95, 0.5));
        QTRY_COMPARE(tale->property("part").toInt(), 2);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, at("welcomeTale", 0.05, 0.5));
        QTRY_COMPARE(tale->property("part").toInt(), 1);
        for (int i = 0; i < 4; ++i)
            QTest::keyClick(app.window, Qt::Key_Space);
        QCOMPARE(tale->property("part").toInt(), 3);
        // The arrows worked the book, and nothing was kept of it.
        QCOMPARE(sheet->property("index").toInt(), 0);
        QVERIFY(app.window->property("book").value<QVariantMap>().isEmpty());
        click("welcomeTab1");
        QCOMPARE(sheet->property("index").toInt(), 1);
        // It lies where it was left.
        QCOMPARE(tale->property("part").toInt(), 3);

        // Mark: keyboard, then a drag, then type and paper.
        QTRY_VERIFY(part("welcomePage") && part("welcomePage")->isEnabled());
        QTest::qWait(300);
        auto *read = scene("welcomePage");
        QVERIFY(read);
        part("welcomePage")->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(read, "mark", Q_ARG(QVariant, 2), Q_ARG(QVariant, 2)));
        QTest::keyClick(app.window, Qt::Key_Right);
        QCOMPARE(read->property("to").toInt(), 3);
        QTest::keyClick(app.window, Qt::Key_Left, Qt::ShiftModifier);
        QCOMPARE(read->property("from").toInt(), 1);
        QCOMPARE(sheet->property("index").toInt(), 1);
        QTest::mousePress(app.window, Qt::LeftButton, {}, at("welcomePage", 0.03, 0.1));
        QTest::mouseMove(app.window, at("welcomePage", 0.3, 0.1));
        QTest::mouseMove(app.window, at("welcomePage", 0.5, 0.1));
        QTest::mouseRelease(app.window, Qt::LeftButton, {}, at("welcomePage", 0.5, 0.1));
        QCOMPARE(read->property("from").toInt(), 0);
        QVERIFY(read->property("to").toInt() > 0);
        QCOMPARE(sheet->property("index").toInt(), 1);
        const int size = read->property("size").toInt();
        click("welcomeBigger");
        QVERIFY(read->property("size").toInt() > size);
        click("welcomePaper2");
        QCOMPARE(read->property("paper").toInt(), 2);

        // Listen: it runs while you watch, and waits while you don't.
        click("welcomeTab2");
        QTRY_VERIFY(part("welcomePlay") && part("welcomePlay")->isEnabled());
        auto *listen = scene("welcomePlay");
        auto *wave = part("welcomeWave");
        QTRY_COMPARE(wave->mapToScene({0, 0}).x() > 0 && wave->mapToScene({0, 0}).x() < 1300, true);
        double place = wave->property("value").toDouble();
        QTest::qWait(60);
        QCOMPARE(wave->property("value").toDouble(), place);
        click("welcomePlay");
        QTRY_VERIFY(wave->property("value").toDouble() > place);
        QTest::keyClick(app.window, Qt::Key_PageDown);
        QVERIFY(!listen->property("playing").toBool());
        place = wave->property("value").toDouble();
        QTest::qWait(60);
        QCOMPARE(wave->property("value").toDouble(), place);
        QTest::keyClick(app.window, Qt::Key_PageUp);
        QTRY_VERIFY(wave->property("value").toDouble() > place);
        click("welcomePlay");
        QVERIFY(!listen->property("running").toBool());
        QTest::mouseClick(app.window, Qt::LeftButton, {}, at("welcomeWave", 0.8));
        QVERIFY(qAbs(wave->property("value").toDouble() - 0.8) < 0.02);
        QCOMPARE(listen->property("chapter").toInt(), 4);
        click("welcomeRate");
        QCOMPARE(listen->property("rate").toDouble(), 1.5);
        click("welcomeKind2");
        QTRY_VERIFY(part("welcomeFetch")->isVisible());
        QTRY_VERIFY(part("welcomeFetch")->width() > 0);
        QTest::qWait(30);
        click("welcomeFetch");
        QTRY_COMPARE(listen->property("saved").toDouble(), 1.0);
        // Nothing of this reached the real player.
        QVERIFY(app.window->property("playState").toString() != "Playing");

        // Compact: the shortcut works the miniature, not the window around it.
        click("welcomeTab3");
        QTRY_VERIFY(part("welcomeShrink") && part("welcomeShrink")->isEnabled());
        auto *compact = scene("welcomeShrink");
        QTRY_VERIFY(compact->property("playing").toBool());
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QVERIFY(compact->property("small").toBool());
        QVERIFY(!app.window->property("compact").toBool());
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QVERIFY(!compact->property("small").toBool());
        // On its way the book keeps to the right edge, on whole pixels.
        QVERIFY(sheet->setProperty("still", false));
        auto *book = part("welcomeBook");
        QVERIFY(book);
        const double full = book->width();
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        const double slack = book->parentItem()->property("gap").toDouble() * 2 + 1;
        double gap = 0;
        bool whole = true;
        QVERIFY(QTest::qWaitFor([&] {
            gap = qMax(gap, book->parentItem()->width() - book->x() - book->width());
            whole = whole && book->width() == qRound(book->width()) && book->x() == qRound(book->x());
            return book->width() <= qRound(book->parentItem()->width() * 0.36);
        }));
        QVERIFY(book->width() < full);
        QVERIFY2(gap <= slack, qPrintable(QString("%1 pixels from the edge").arg(gap)));
        QVERIFY(whole);
        QVERIFY(sheet->setProperty("still", true));

        // Sync: either machine can lead, and with motion it takes a moment.
        click("welcomeTab4");
        QTRY_VERIFY(part("welcomePlace1") && part("welcomePlace1")->isEnabled());
        part("welcomePlace1")->forceActiveFocus();
        const double before = part("welcomePlace0")->property("value").toDouble();
        QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_VERIFY(part("welcomePlace0")->property("value").toDouble() > before);
        QVERIFY(sheet->setProperty("still", false));
        QTest::keyClick(app.window, Qt::Key_Right);
        QVERIFY(part("welcomePlace0")->property("value").toDouble() < part("welcomePlace1")->property("value").toDouble());
        QTRY_COMPARE(part("welcomePlace0")->property("value"), part("welcomePlace1")->property("value"));
        QVERIFY(sheet->setProperty("still", true));

        // Start: the colors are the real setting, and a podcast is one press away.
        click("welcomeTab5");
        QTRY_VERIFY(part("welcomeColors1") && part("welcomeColors1")->isEnabled());
        QVERIFY(!part("welcomeSkip")->isVisible());
        QTest::qWait(30);
        click("welcomeColors1");
        QCOMPARE(app.backend.get("desktopColors", 0).toInt(), 1);
        click("welcomeColors0");
        QCOMPARE(app.backend.get("desktopColors", 0).toInt(), 0);
        part("welcome_podcast")->forceActiveFocus();
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_VERIFY(gone());
        QTRY_VERIFY(app.window->activeFocusItem()
                    && app.window->activeFocusItem()->property("placeholderText").toString() == "Podcast name");
        QTest::keyClick(app.window, Qt::Key_Escape);

        // Tab alone reaches every scene's controls and never one out of sight.
        QTRY_VERIFY(!app.window->activeFocusItem() || app.window->activeFocusItem()->property("placeholderText").toString() != "Podcast name");
        QTest::qWait(300); // that dialog's own way out
        sheet = open();
        QVERIFY(sheet);
        QVERIFY(sheet->setProperty("still", true));
        QTest::qWait(400);
        for (int i = 0; i < 6; ++i) {
            QVERIFY(sheet->setProperty("index", i));
            QSet<QString> met;
            for (int n = 0; n < 24; ++n) {
                QTest::keyClick(app.window, Qt::Key_Tab);
                auto *focus = app.window->activeFocusItem();
                QVERIFY(focus && focus->isEnabled() && focus->isVisible());
                met << focus->objectName();
            }
            const QString own = QStringList{"welcomeLeaf", "welcomePage", "welcomeWave", "welcomeShrink", "welcomePlace1", "welcome_files"}[i];
            QVERIFY2(met.contains(own) && met.contains("welcomeNext"), qPrintable(own + ": " + QStringList(met.values()).join(' ')));
        }
        click("welcomeNext");
        QTRY_VERIFY(gone());

        // A finger turns the page of the book, and goes to the next scene elsewhere.
        sheet = open();
        QVERIFY(sheet);
        QVERIFY(sheet->setProperty("still", true));
        QTest::qWait(400);
        std::unique_ptr<QPointingDevice> finger(QTest::createTouchDevice());
        const auto sweep = [&](QPoint from) {
            QTest::touchEvent(app.window, finger.get()).press(0, from, app.window);
            for (int x = 20; x <= 400; x += 20) {
                QTest::qWait(8);
                QTest::touchEvent(app.window, finger.get()).move(0, from - QPoint(x, 0), app.window);
            }
            QTest::touchEvent(app.window, finger.get()).release(0, from - QPoint(400, 0), app.window);
        };
        QTRY_VERIFY(part("welcomeTale") && part("welcomeTale")->property("counted").toBool());
        sweep(at("welcomeTale", 0.9, 0.8));
        QTRY_COMPARE(part("welcomeTale")->property("part").toInt(), 1);
        QCOMPARE(sheet->property("index").toInt(), 0);
        QVERIFY(sheet->setProperty("index", 1));
        QTest::qWait(300);
        sweep(at("welcomePage", 0.5, 0.5) + QPoint(500, 0));
        QTRY_COMPARE(sheet->property("index").toInt(), 2);
        click("welcomeSkip");
        QTRY_VERIFY(gone());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void introductionMarksAWholeClause() {
        const QMap<QString, QString> samples{{"en", "She found the page where she had stopped"},
                                             {"no", "Hun fant siden der hun hadde stoppet"},
                                             {"da", "Hun fandt siden, hvor hun var stoppet"}};
        for (auto it = samples.begin(); it != samples.end(); ++it) {
            QTemporaryDir dir;
            QVERIFY(write(dir.filePath("language"), it.key().toUtf8()));
            Translator translator(dir.filePath("language"));
            QCOMPARE(translator.language(), it.key());
            QCoreApplication::installTranslator(&translator);
            const auto reset = qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
            Stage app;
            QVERIFY(app.ready());
            auto *welcome = app.window->findChild<QObject *>("welcome");
            QVERIFY(welcome && QMetaObject::invokeMethod(welcome, "open"));
            auto *sheet = welcome->property("item").value<QObject *>();
            QVERIFY(sheet && QTest::qWaitFor([&] { return sheet->property("opened").toBool(); }));
            QVERIFY(sheet->setProperty("index", 1));
            QTRY_VERIFY(item(app.window->contentItem(), "welcomePage"));
            // The text the page tells a screen reader, once the demonstration is over.
            auto *read = item(app.window->contentItem(), "welcomePage")->parentItem();
            while (read && !read->property("marked").isValid())
                read = read->parentItem();
            QVERIFY(read);
            QTRY_COMPARE(read->property("marked").toString(), it.value());
            QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        }
    }

    void pageTurnLandsOnce() {
        Turning turn;
        QVERIFY2(turn.leaf, qPrintable(turn.warnings.join('\n')));
        QSignalSpy landed(turn.leaf.get(), SIGNAL(landed(int))), returned(turn.leaf.get(), SIGNAL(returned()));
        QVERIFY(!turn.busy());
        turn.call("turn", 1);
        QVERIFY(turn.busy());
        QCOMPARE(landed.count(), 0);
        QTRY_COMPARE(landed.count(), 1);
        QCOMPARE(landed.takeFirst().first().toInt(), 1);
        QVERIFY(!turn.busy());

        // A key during a turn lands it and turns again. Held down, none are queued.
        QTest::qWait(150);
        turn.call("turn", -1);
        QTest::qWait(150);
        QVERIFY(turn.busy());
        turn.call("turn", 1);
        QCOMPARE(landed.count(), 1);
        QCOMPARE(landed.first().first().toInt(), -1);
        QVERIFY(turn.busy());
        for (int i = 0; i < 5; ++i)
            turn.call("turn", 1);
        QCOMPARE(landed.count(), 7);
        QVERIFY(!turn.busy());

        QTest::qWait(150);
        turn.call("turn", 1);
        QVERIFY(turn.busy());
        turn.call("finish");
        QCOMPARE(landed.count(), 8);
        turn.call("finish");
        QCOMPARE(landed.count(), 8);
        // A new size makes the picture wrong, so the leaf lands.
        QTest::qWait(150);
        turn.call("turn", 1);
        turn.leaf->setWidth(700);
        QVERIFY(!turn.busy());
        QCOMPARE(landed.count(), 9);
        QCOMPARE(returned.count(), 0);
        QVERIFY2(turn.warnings.isEmpty(), qPrintable(turn.warnings.join('\n')));
    }

    // A leaf made ready for a finger that may never move is not a turn.
    void pageTurnIsReadyBeforeTheFingerMoves() {
        Turning turn;
        QVERIFY2(turn.leaf, qPrintable(turn.warnings.join('\n')));
        QSignalSpy landed(turn.leaf.get(), SIGNAL(landed(int))), returned(turn.leaf.get(), SIGNAL(returned()));
        turn.call("prepare");
        QCOMPARE(turn.number("phase"), -2.);
        QVERIFY(!turn.busy());
        turn.call("finish");
        QCOMPARE(turn.number("phase"), 0.);
        turn.call("prepare");
        QTest::qWait(60);
        turn.begin(1, {784, 300});
        QVERIFY(turn.busy());
        turn.call("move", QPointF(300, 300));
        const QPointF off = turn.drawn() - QPointF(300, 300);
        QVERIFY(std::hypot(off.x(), off.y()) < 0.5);
        QCOMPARE(landed.count() + returned.count(), 0);
        turn.call("finish");
        QCOMPARE(landed.count(), 1);
        // A key may come instead of the finger.
        QTest::qWait(150);
        turn.call("prepare");
        turn.call("turn", -1);
        QVERIFY(turn.busy());
        QCOMPARE(landed.count(), 1);
        QTRY_COMPARE(landed.count(), 2);
        QCOMPARE(returned.count(), 0);
        QVERIFY2(turn.warnings.isEmpty(), qPrintable(turn.warnings.join('\n')));
    }

    void pageTurnFollowsTheFinger_data() {
        QTest::addColumn<QByteArray>("kind");
        QTest::addColumn<int>("way");
        QTest::newRow("forward") << QByteArray() << 1;
        QTest::newRow("back") << QByteArray() << -1;
        QTest::newRow("mirrored") << QByteArray("; mirrored: true") << 1;
        QTest::newRow("single") << QByteArray("; spread: false") << 1;
    }
    void pageTurnFollowsTheFinger() {
        QFETCH(QByteArray, kind);
        QFETCH(int, way);
        Turning turn("canDraw: true" + kind);
        QVERIFY2(turn.leaf, qPrintable(turn.warnings.join('\n')));
        const double spine = turn.number("spine"), page = turn.number("pageWidth");
        for (const double from : {0.02, 0.5, 0.98}) {
            const int side = way * (kind.contains("mirrored") ? -1 : 1);
            const QPointF start(spine + side * page * 0.98, 600 * from);
            turn.begin(way, start);
            QVERIFY(turn.busy());
            // Flat until the finger moves, wherever it was put down.
            QVERIFY(std::abs(turn.drawn().x() - (spine + side * page)) < 0.01);
            for (double x = 0.5; x > -0.8; x -= 0.1) {
                // Within what the paper reaches from both ends of the spine.
                const QPointF finger(spine + side * page * x, 600 * from + (300 - 600 * from) * 0.15);
                turn.call("move", finger);
                const QPointF off = turn.drawn() - finger;
                QVERIFY2(std::hypot(off.x(), off.y()) < 0.5,
                         qPrintable(QString("from %1 at %2: off by %3, %4").arg(from).arg(x).arg(off.x()).arg(off.y())));
            }
            turn.call("finish");
            QVERIFY(!turn.busy());
        }
        QVERIFY2(turn.warnings.isEmpty(), qPrintable(turn.warnings.join('\n')));
    }

    void pageTurnIsLetGo() {
        Turning turn;
        QVERIFY(turn.leaf);
        QSignalSpy landed(turn.leaf.get(), SIGNAL(landed(int))), returned(turn.leaf.get(), SIGNAL(returned()));
        const auto drag = [&](double to, QPointF velocity) {
            turn.begin(1, QPointF(795, 590));
            turn.call("move", QPointF(to, 500));
            turn.call("release", velocity);
        };
        drag(700, QPointF(0, 0));
        QVERIFY(turn.busy());
        QTRY_COMPARE(returned.count(), 1);
        QCOMPARE(landed.count(), 0);
        drag(700, QPointF(-1200, 0));
        QTRY_COMPARE(landed.count(), 1);
        drag(250, QPointF(0, 0));
        QTRY_COMPARE(landed.count(), 2);
        drag(250, QPointF(1200, 0));
        QTRY_COMPARE(returned.count(), 2);
        // Let go of, and hurried along.
        drag(250, QPointF(0, 0));
        turn.call("finish");
        QCOMPARE(landed.count(), 3);
        QCOMPARE(returned.count(), 2);
        QVERIFY2(turn.warnings.isEmpty(), qPrintable(turn.warnings.join('\n')));
    }

    // At a scale like 1.5 text only stays sharp if the picture of a page begins and
    // ends on whole pixels, wherever the page is.
    void pageTurnKeepsToWholePixels() {
        Turning turn;
        QVERIFY2(turn.leaf, qPrintable(turn.warnings.join('\n')));
        turn.leaf->setPosition({53, 27});
        turn.leaf->setSize({594, 541});
        turn.call("turn", 1);
        for (const auto &[name, x] : {std::pair{"frontPlace", 53. + 297}, std::pair{"backPlace", 53.}}) {
            const auto place = turn.leaf->property(name).toRectF();
            for (const double edge : {x + place.left(), 27 + place.top(), place.width(), place.height()})
                QCOMPARE(std::fmod(edge, 60), 0.);
            QVERIFY(place.contains(QRectF(0, 0, 297, 541)));
        }
        QVERIFY2(turn.warnings.isEmpty(), qPrintable(turn.warnings.join('\n')));
    }

    // Without a graphics chip, or with moving graphics off, the page just changes.
    void pageTurnWithoutMotion_data() {
        QTest::addColumn<QByteArray>("properties");
        QTest::newRow("software") << QByteArray();
        QTest::newRow("still") << QByteArray("canDraw: true; animated: false");
    }
    void pageTurnWithoutMotion() {
        QFETCH(QByteArray, properties);
        Turning turn(properties);
        QVERIFY(turn.leaf);
        QSignalSpy landed(turn.leaf.get(), SIGNAL(landed(int))), returned(turn.leaf.get(), SIGNAL(returned()));
        turn.call("prime");
        turn.call("prepare");
        QCOMPARE(turn.number("phase"), 0.);
        turn.call("turn", 1);
        QCOMPARE(landed.count(), 1);
        turn.begin(-1, QPointF(5, 300));
        turn.call("move", QPointF(600, 300));
        turn.call("release", QPointF(0, 0));
        QCOMPARE(landed.count(), 2);
        turn.begin(1, QPointF(795, 300));
        turn.call("move", QPointF(780, 300));
        turn.call("release", QPointF(0, 0));
        QCOMPARE(returned.count(), 1);
        QVERIFY(!turn.busy());
        QVERIFY2(turn.warnings.isEmpty(), qPrintable(turn.warnings.join('\n')));
    }

    // What a daily reader and listener does outside the book itself. The rows
    // come from a stand-in for the worker, so no test needs a network.
private:
    static QVariantMap media(const QString &key, int kind, const QVariantMap &more = {}) {
        QVariantMap row{{"key", key}, {"title", "Title " + key}, {"author", "Someone"}, {"kind", kind},
                        {"ext", kind == 2 ? "RSS" : kind ? "WAV" : "TXT"}, {"source", "https://example.org/" + key}};
        for (auto it = more.begin(); it != more.end(); ++it)
            row[it.key()] = it.value();
        return row;
    }
    static const QByteArray &answers() {
        static const QByteArray script("name = here + '/' + job['op'] + '.json'\n"
                                       "print(open(name).read() if os.path.exists(name) else '{}', flush=True)\n");
        return script;
    }
    static bool fetch(Stage &app, FakeWorker &worker, const QVariantList &rows, const QString &op = "feed", const QString &src = "x") {
        write(worker.dir.filePath(op + ".json"), QJsonDocument(QJsonObject{{"rows", QJsonArray::fromVariantList(rows)}}).toJson(QJsonDocument::Compact));
        QSignalSpy done(&app.backend, &Backend::result);
        app.backend.run(op, src);
        const bool came = QTest::qWaitFor([&] { return done.count() > 0; }, 5000);
        QTest::qWait(60);
        return came;
    }
    static QStringList keysOf(const QVariant &rows) {
        QStringList keys;
        for (const auto &row : rows.toList())
            keys << row.toMap()["key"].toString();
        return keys;
    }
    static void press(QQuickItem *target) {
        QTest::mouseClick(target->window(), Qt::LeftButton, {}, target->mapToScene({target->width() / 2, target->height() / 2}).toPoint());
    }

    // What can be pressed and says this, in the window or a menu or sheet over it.
    static QQuickItem *saying(QQuickItem *from, const QString &text) {
        for (auto *child : from->childItems()) {
            if (!child->isVisible() || !child->isEnabled())
                continue;
            if (auto *found = saying(child, text))
                return found;
            if (child->inherits("QQuickAbstractButton") && child->property("text").toString() == text && child->width() > 0)
                return child;
        }
        return nullptr;
    }
    // A small internet on loopback. It counts what is asked for.
    struct Web {
        QTcpServer server;
        QHash<QString, QByteArray> pages;
        QHash<QString, QString> moved;
        QStringList asked;
        QString url;
        // Only who says this in the Authorization header is let in.
        QByteArray login;
        // How long a page takes in ms, and how many it sends at once before it hangs up on the next.
        QHash<QString, int> slow;
        int crowd = 99, busy = 0, busiest = 0;
        Web() {
            server.listen(QHostAddress::LocalHost);
            url = QString("http://127.0.0.1:%1").arg(server.serverPort());
            QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
                auto *socket = server.nextPendingConnection();
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                    const auto head = socket->peek(8192);
                    if (!head.contains("\r\n\r\n"))
                        return;
                    socket->readAll();
                    const QString path = QString::fromUtf8(head.split(' ').value(1));
                    asked << path;
                    if (!login.isEmpty() && !head.contains(login))
                        socket->write("HTTP/1.1 401 Unauthorized\r\nConnection: close\r\nWWW-Authenticate: Basic realm=\"x\"\r\nContent-Length: 0\r\n\r\n");
                    else if (slow.contains(path) && busy >= crowd)
                        ;
                    else if (slow.contains(path) && pages.contains(path)) {
                        busiest = qMax(busiest, ++busy);
                        QObject::connect(socket, &QObject::destroyed, &server, [this] { --busy; });
                        socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + QByteArray::number(pages[path].size()) + "\r\n\r\n");
                        auto *clock = new QTimer(socket);
                        const auto page = pages[path];
                        QObject::connect(clock, &QTimer::timeout, socket, [=, at = 0]() mutable {
                            socket->write(page.mid(page.size() * at / 20, page.size() * (at + 1) / 20 - page.size() * at / 20));
                            if (++at == 20) {
                                clock->stop();
                                socket->disconnectFromHost();
                            }
                        });
                        clock->start(slow[path] / 20);
                        return;
                    } else if (moved.contains(path))
                        socket->write("HTTP/1.1 302 Found\r\nConnection: close\r\nContent-Length: 0\r\nLocation: " + moved[path].toUtf8() + "\r\n\r\n");
                    else if (pages.contains(path))
                        socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + QByteArray::number(pages[path].size()) + "\r\n\r\n" + pages[path]);
                    else
                        socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
                    socket->disconnectFromHost();
                });
                QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            });
        }
    };

private slots:
    // Shows the window as in view, and gives the one to click in.
    static QQuickWindow *arranged(Stage &app, const QString &view) {
        if (view == "compact") {
            QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, true));
            auto *pocket = app.window->findChild<QQuickWindow *>("pocket");
            return pocket && QTest::qWaitFor([&] { return pocket->isVisible(); }) ? pocket : nullptr;
        }
        app.window->resize(view == "wide" ? 1300 : view == "medium" ? 900 : 480, 800);
        return app.window;
    }
    // Clicks what says this, once it holds still.
    static bool tapped(QQuickWindow *shown, const QString &text) {
        QQuickItem *target = nullptr;
        QPointF place;
        int still = 0;
        if (!QTest::qWaitFor([&] {
                target = saying(shown->contentItem(), text);
                const auto now = target ? target->mapToScene({0, 0}) : QPointF(-1, -1);
                still = target && now == place ? still + 1 : 0;
                place = now;
                return still > 12;
            }, 5000))
            return false;
        press(target);
        return true;
    }
    static QQuickItem *lineOf(QQuickItem *list, int index) {
        QQuickItem *line = nullptr;
        if (list) QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, line), Q_ARG(int, index));
        return line;
    }

    // A catalog that has names only. The book keeps its cover, and it can be undone.
    void namesWithoutACoverAreChosenByHand_data() {
        QTest::addColumn<QString>("view");
        for (const char *view : {"wide", "medium", "narrow", "compact"})
            QTest::newRow(view) << view;
    }
    void namesWithoutACoverAreChosenByHand() {
        QFETCH(QString, view);
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        const auto paint = [&](const QString &name) {
            QImage image(80, 120, QImage::Format_RGB32);
            image.fill(Qt::darkGreen);
            image.save(app.dir.filePath(name));
            return "file://" + app.dir.filePath(name);
        };
        const QString own = paint("own.png"), other = paint("other.png");
        QVERIFY(fetch(app, worker, {media("/x/plain.txt", 0, {{"title", "plain"}, {"cover", own}})}));
        const auto say = [&](const QString &op, const QJsonObject &data) {
            write(worker.dir.filePath(op + ".json"), QJsonDocument(data).toJson(QJsonDocument::Compact));
        };
        const auto hit = [&](const QString &title, const QString &thumb, const QJsonArray &pictures) {
            return QJsonObject{{"title", title}, {"author", "Writer"}, {"year", "1989"}, {"origin", "Nasjonalbiblioteket"}, {"thumb", thumb}, {"pictures", pictures}};
        };
        say("lookup", {{"answers", QJsonArray{hit("Names only", "", {}), hit("With a cover", other, {"https://example.org/a.jpg"})}}, {"asked", QJsonObject{{"title", "plain"}, {"author", ""}}}});
        say("cover", {{"error", "Cover not found"}});
        QQuickWindow *shown = arranged(app, view);
        QVERIFY(shown);
        const auto now = [&] { return app.backend.library()[0].toMap(); };
        const auto text = [&](const char *source) { return app.translator.translate("Main", source); };
        auto *shelf = item(shown->contentItem(), "shelf");
        QVERIFY(shelf);
        const auto open = [&] {
            QTest::qWait(300);
            auto *line = lineOf(shelf, 0);
            if (!line) return false;
            QTest::mouseClick(shown, Qt::RightButton, {}, line->mapToScene({line->width() / 2, line->height() / 2}).toPoint());
            return tapped(shown, text("Find title and cover online…"));
        };
        QTRY_VERIFY(lineOf(shelf, 0));
        QVERIFY(open());
        auto *hits = item(shown->contentItem(), "lookupHits");
        QVERIFY(hits);
        QTRY_COMPARE(hits->property("count").toInt(), 2);
        QVERIFY(tapped(shown, text("Change only the cover")));
        QTRY_COMPARE(hits->property("count").toInt(), 1);
        QVERIFY(tapped(shown, text("Change only the cover")));
        QTRY_COMPARE(hits->property("count").toInt(), 2);
        if (const auto to = qgetenv("BOOKIRO_LOOK"); !to.isEmpty()) shown->grabWindow().save(to + "/" + view + ".png");
        QTRY_VERIFY(lineOf(hits, 0));
        press(lineOf(hits, 0));
        QTRY_COMPARE(now()["title"].toString(), QString("Names only"));
        QCOMPARE(now()["author"].toString(), QString("Writer"));
        QCOMPARE(now()["cover"].toString(), own);
        QVERIFY(!now().contains("picked"));
        QVERIFY(app.window->property("message").toString().contains("Names only"));
        const auto undo = [&] {
            auto *button = item(shown->contentItem(), "undo");
            if (!button || !QTest::qWaitFor([&] { return button->isVisible(); })) return false;
            QTest::qWait(400);
            press(button);
            return QTest::qWaitFor([&] { return now()["title"].toString() == "plain"; });
        };
        QVERIFY(undo());

        // One whose cover cannot be had says so, and is taken back as well.
        QVERIFY(open());
        QTRY_COMPARE(hits->property("count").toInt(), 2);
        QTRY_VERIFY(lineOf(hits, 1));
        QTest::qWait(400);
        press(lineOf(hits, 1));
        QTRY_COMPARE(now()["title"].toString(), QString("With a cover"));
        QCOMPARE(now()["cover"].toString(), own);
        QVERIFY(!app.window->property("message").toString().contains("With a cover"));
        QVERIFY(undo());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // From the address of a feed to an episode heard without a network, and
    // out again, with nothing but clicks and keys and the real worker.
    void aPodcastIsFollowedKeptAndLeftByHand_data() {
        QTest::addColumn<QString>("view");
        for (const char *view : {"wide", "medium", "narrow", "compact"})
            QTest::newRow(view) << view;
    }
    void aPodcastIsFollowedKeptAndLeftByHand() {
        QFETCH(QString, view);
        QTemporaryDir home;
        const QByteArray before = qgetenv("HOME"), config = qgetenv("XDG_CONFIG_HOME");
        qputenv("HOME", home.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", home.filePath("config").toUtf8());
        const auto back = qScopeGuard([&] { qputenv("HOME", before); qputenv("XDG_CONFIG_HOME", config); });
        const QString downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        QVERIFY2(downloads.startsWith(home.path()), qPrintable(downloads));
        Web web;
        const QString tone = home.filePath("tone.wav");
        QVERIFY(writeTone(tone, {{30, 0.4}}));
        QFile sound(tone);
        QVERIFY(sound.open(QIODevice::ReadOnly));
        web.pages["/one.wav"] = sound.readAll();
        web.moved["/old"] = "/rss";
        web.moved["/audio"] = "/one.wav";
        web.pages["/rss"] = ("<rss><channel><title>Fjord &amp; fjell</title><item><title>Første &#8211; tur</title><guid>1</guid><enclosure url=\"" + web.url + "/audio\"/></item></channel></rss>").toUtf8();

        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.window->setProperty("muteForTest", true));
        QQuickWindow *shown = app.window;
        if (view == "compact") {
            QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, true));
            shown = app.window->findChild<QQuickWindow *>("pocket");
            QTRY_VERIFY(shown->isVisible());
        } else {
            app.window->resize(view == "wide" ? 1300 : view == "medium" ? 900 : 480, 800);
        }
        QTest::qWait(150);
        const auto tap = [&](const QString &text) {
            QQuickItem *target = nullptr;
            // It must hold still, or the click lands beside it.
            QPointF place;
            int still = 0;
            if (!QTest::qWaitFor([&] {
                    target = saying(shown->contentItem(), text);
                    const auto now = target ? target->mapToScene({0, 0}) : QPointF(-1, -1);
                    still = target && now == place ? still + 1 : 0;
                    place = now;
                    return still > 12;
                }, 5000))
                return false;
            press(target);
            return true;
        };
        const QSet<QString> old = [&] { QSet<QString> keys; for (const auto &row : app.backend.library()) keys << row.toMap()["key"].toString(); return keys; }();
        QVERIFY(old.isEmpty());
        // Podcasts, then what an empty shelf offers.
        QTest::keyClick(shown, Qt::Key_3, Qt::ControlModifier);
        QVERIFY(tap(app.translator.translate("Main", "Follow a podcast")));
        auto *link = app.window->findChild<QObject *>("link");
        QTRY_VERIFY(link->property("opened").toBool());
        auto *field = qobject_cast<QQuickItem *>(shown->activeFocusItem());
        QVERIFY(field && field->inherits("QQuickTextField"));
        for (const QChar c : web.url + "/old")
            QTest::keyClick(shown, c.toLatin1());
        // It opens on the search by name. An address is still an address.
        QTest::keyClick(shown, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 1, 10000);
        QTRY_VERIFY(!link->property("visible").toBool());
        auto row = app.backend.library()[0].toMap();
        QCOMPARE(row["title"].toString(), QString::fromUtf8("Første – tur"));
        QCOMPARE(row["author"].toString(), QString("Fjord & fjell"));

        // Kept for later.
        auto *shelf = item(shown->contentItem(), "shelf");
        QTRY_COMPARE(shelf->property("count").toInt(), 1);
        QTest::qWait(400);
        const auto first = [&] {
            QQuickItem *line = nullptr;
            QMetaObject::invokeMethod(shelf, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, line), Q_ARG(int, 0));
            return line;
        };
        const auto ask = [&] {
            auto *line = first();
            QTest::mouseClick(shown, Qt::RightButton, {}, line->mapToScene({line->width() / 2, line->height() / 2}).toPoint());
        };
        ask();
        QVERIFY(tap(app.translator.translate("Main", "Download episode")));
        const auto kept = [&] { return QUrl(app.backend.get("offline" + row["key"].toString(), "").toString()).toLocalFile(); };
        QTRY_VERIFY_WITH_TIMEOUT(!kept().isEmpty(), 10000);
        QVERIFY(kept().startsWith(home.path()));
        QCOMPARE(QFileInfo(kept()).size(), QFileInfo(tone).size());

        // The network is gone, and it plays.
        web.server.close();
        const int asked = web.asked.size();
        const auto hear = [&] {
            QTRY_VERIFY_WITH_TIMEOUT(app.window->property("mediaPosition").toDouble() > 200, 10000);
            QTest::keyClick(shown, Qt::Key_Escape);
            QTRY_VERIFY(!app.window->findChild<QObject *>("nowPlaying")->property("visible").toBool());
        };
        QTest::qWait(300);
        press(first());
        hear();
        QCOMPARE(app.window->property("mediaDuration").toInt() / 1000, 30);
        QCOMPARE(web.asked.size(), asked);

        // Someone cleans up in Downloads. It is heard from the net again, and can be fetched anew.
        QVERIFY(QFile::remove(kept()));
        QVERIFY(web.server.listen(QHostAddress::LocalHost, QUrl(web.url).port()));
        QMetaObject::invokeMethod(app.window, "closePlayer");
        QTest::qWait(300);
        press(first());
        hear();
        QVERIFY(web.asked.size() > asked);
        QTest::qWait(300);
        ask();
        QVERIFY(tap(app.translator.translate("Main", "Download episode")));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(kept()).size() == QFileInfo(tone).size(), 10000);

        // The file goes, the episode and how far it is heard stay.
        const QString file = kept(), heard = app.backend.get("audio" + row["key"].toString(), "").toString();
        QVERIFY(heard.toInt() > 0);
        QTest::qWait(300);
        ask();
        QVERIFY(tap(app.translator.translate("Main", "Delete download")));
        QTRY_VERIFY(!QFileInfo::exists(file));
        QCOMPARE(app.backend.library().size(), 1);
        QCOMPARE(app.backend.get("audio" + row["key"].toString(), "").toString(), heard);
        QTest::qWait(300);
        ask();
        QVERIFY(tap(app.translator.translate("Main", "Download episode")));
        QTRY_VERIFY_WITH_TIMEOUT(!kept().isEmpty() && QFileInfo(kept()).size() == QFileInfo(tone).size(), 10000);
        // Nothing outside the folder for episodes is deleted, not even through a link in it.
        QVERIFY(!app.backend.discard(QUrl::fromLocalFile(tone)));
        const QString folder = QFileInfo(kept()).path();
        QVERIFY(QFile::link(tone, folder + "/link.audio"));
        QVERIFY(!app.backend.discard(QUrl::fromLocalFile(folder + "/link.audio")));
        QVERIFY(!app.backend.discard(QUrl::fromLocalFile(folder + "/../../../tone.wav")));
        QVERIFY(!app.backend.discard(QUrl()));
        QVERIFY(QFileInfo::exists(tone));

        // Left, and taken back.
        QTest::qWait(300);
        ask();
        QVERIFY(tap(app.translator.translate("Main", "Stop following %1").replace("%1", "Fjord & fjell")));
        QTRY_COMPARE(app.backend.library().size(), 0);
        QCOMPARE(app.window->property("track").toMap().size(), 0);
        auto *undo = item(shown->contentItem(), "undo");
        QTRY_VERIFY(undo && undo->isVisible());
        QTest::qWait(100);
        press(undo);
        QTRY_COMPARE(app.backend.library().size(), 1);
        QVERIFY(!kept().isEmpty());

        // Deleted while the file itself is what is heard. The sound goes on, also after a pause.
        const auto at = [&] { return app.window->property("mediaPosition").toDouble(); };
        const auto state = [&] { return app.window->property("playState").toString(); };
        const int quiet = web.asked.size();
        QTRY_VERIFY(first());
        QTest::qWait(400);
        press(first());
        hear();
        QCOMPARE(web.asked.size(), quiet);
        const QString heardFile = kept();
        QTest::qWait(300);
        ask();
        QVERIFY(tap(app.translator.translate("Main", "Delete download")));
        QTRY_VERIFY(!QFileInfo::exists(heardFile));
        QVERIFY(kept().isEmpty());
        const double then = at();
        QTRY_VERIFY(at() > then + 500);
        QCOMPARE(state(), QString("Playing"));
        QTest::keyClick(shown, Qt::Key_Space, Qt::ControlModifier);
        QTRY_COMPARE(state(), QString("Paused"));
        const double paused = at();
        QTest::keyClick(shown, Qt::Key_Space, Qt::ControlModifier);
        QTRY_VERIFY(at() > paused + 500);
        QCOMPARE(web.asked.size(), quiet);
        // Started again, it comes from the net.
        QTRY_VERIFY(first());
        press(first());
        QTRY_VERIFY_WITH_TIMEOUT(web.asked.size() > quiet, 10000);
        hear();
        QCOMPARE(state(), QString("Playing"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // Dropped files, a backup of them with what was done to them, and that
    // backup dropped on an empty library.
    void droppedFilesComeBackFromABackup_data() {
        QTest::addColumn<QString>("view");
        for (const char *view : {"wide", "medium", "narrow", "compact"})
            QTest::newRow(view) << view;
    }
    void droppedFilesComeBackFromABackup() {
        QFETCH(QString, view);
        QTemporaryDir home;
        const QByteArray before = qgetenv("HOME"), config = qgetenv("XDG_CONFIG_HOME");
        qputenv("HOME", home.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", home.filePath("config").toUtf8());
        const auto back = qScopeGuard([&] { qputenv("HOME", before); qputenv("XDG_CONFIG_HOME", config); });
        QVERIFY(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation).startsWith(home.path()));
        QVERIFY(QDir().mkpath(home.filePath("in/Åse & co #1/100% ferdig?")));
        write(home.filePath("in/Åse & co #1/100% ferdig?/Snø ;'\"[1].txt"), "Snow and more snow");
        write(home.filePath("in/plain.txt"), "Plain");
        const QString zip = home.filePath("Alt mitt.ZIP");

        const auto open = [&](Stage &app) -> QQuickWindow * {
            if (!app.ready())
                return nullptr;
            if (view == "compact") {
                QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, true));
                auto *pocket = app.window->findChild<QQuickWindow *>("pocket");
                return QTest::qWaitFor([&] { return pocket->isVisible(); }) ? pocket : nullptr;
            }
            app.window->resize(view == "wide" ? 1300 : view == "medium" ? 900 : 480, 800);
            return app.window;
        };
        const auto drop = [](QQuickWindow *shown, const QList<QUrl> &urls) {
            QMimeData data;
            data.setUrls(urls);
            const QPoint at(shown->width() / 2, shown->height() / 2);
            QDragEnterEvent enter(at, Qt::CopyAction, &data, Qt::LeftButton, {});
            QCoreApplication::sendEvent(shown, &enter);
            QDropEvent fall(at, Qt::CopyAction, &data, Qt::LeftButton, {});
            QCoreApplication::sendEvent(shown, &fall);
        };
        const auto row = [](Stage &app, const QString &title) {
            for (const auto &item : app.backend.library())
                if (item.toMap()["title"] == title)
                    return item.toMap();
            return QVariantMap{};
        };
        const QString snow = QString::fromUtf8("Snø ;'\"[1]");
        {
            Stage app;
            auto *shown = open(app);
            QVERIFY(shown);
            QTest::qWait(150);
            drop(shown, {QUrl::fromLocalFile(home.filePath("in/Åse & co #1")), QUrl::fromLocalFile(home.filePath("in/plain.txt"))});
            QCOMPARE(app.backend.property("working").toStringList(), QStringList{"scan"});
            QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 2, 10000);
            const auto book = row(app, snow);
            QVERIFY(!book.isEmpty());
            QMetaObject::invokeMethod(app.window, "setFinished", Q_ARG(QVariant, book), Q_ARG(QVariant, true));
            // The system's own dialog can't be clicked here, so it answers.
            auto *dialog = app.window->findChild<QObject *>("exportDialog");
            QVERIFY(dialog);
            // One is gone. The others are saved, and it says which is not.
            const QString partial = home.filePath("Nesten alt.zip"), plain = home.filePath("in/plain.txt");
            QVERIFY(QFile::rename(plain, plain + "~"));
            dialog->setProperty("selectedFile", QUrl::fromLocalFile(partial));
            QMetaObject::invokeMethod(dialog, "accepted");
            QQuickItem *seen = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT((seen = saying(shown->contentItem(), "OK")), 10000);
            auto *names = item(shown->contentItem(), "leftNames");
            QVERIFY(names);
            QCOMPARE(names->property("count").toInt(), 1);
            QTRY_VERIFY(names->height() > 10);
            QVERIFY(QFileInfo(partial).size() > 0);
            QTest::qWait(400);
            if (qEnvironmentVariableIsSet("BOOKIRO_SHOTS"))
                shown->grabWindow().save(qEnvironmentVariable("BOOKIRO_SHOTS") + "/left-" + view + ".png");
            press(seen);
            QTRY_VERIFY(!app.window->findChild<QObject *>("leftOut")->property("visible").toBool());
            QVERIFY(QFile::rename(plain + "~", plain));
            dialog->setProperty("selectedFile", QUrl::fromLocalFile(zip));
            QMetaObject::invokeMethod(dialog, "accepted");
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(zip).size() > 0, 10000);
            QTRY_VERIFY(app.backend.property("working").toStringList().isEmpty());
            QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        }
        QVERIFY(QDir(home.filePath("in")).removeRecursively());
        Stage app;
        auto *shown = open(app);
        QVERIFY(shown);
        QVERIFY(app.backend.library().isEmpty());
        QTest::qWait(150);
        drop(shown, {QUrl::fromLocalFile(zip)});
        QQuickItem *ok = nullptr;
        QTRY_VERIFY((ok = saying(shown->contentItem(), "OK")));
        QTest::qWait(400);
        press(ok);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 2, 10000);
        const auto book = row(app, snow), plain = row(app, "plain");
        QVERIFY(QFileInfo::exists(book["key"].toString()));
        QCOMPARE(app.backend.get("progress" + book["key"].toString(), "").toString(), QString::fromUtf8("✓"));
        QCOMPARE(app.backend.get("progress" + plain["key"].toString(), "").toString(), QString());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // A link let go over the window does what pasting it does.
    void droppedLinksAreFollowed_data() { droppedFilesComeBackFromABackup_data(); }
    void droppedLinksAreFollowed() {
        QFETCH(QString, view);
        Web web;
        web.pages["/rss"] = "<rss><channel><title>Show</title><item><title>One</title><enclosure url=\"https://x.org/1\"/></item></channel></rss>";
        web.pages["/two"] = web.pages["/rss"];
        Stage app;
        QVERIFY(app.ready());
        QQuickWindow *shown = app.window;
        if (view == "compact") {
            QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, true));
            shown = app.window->findChild<QQuickWindow *>("pocket");
            QVERIFY(shown);
            QTRY_VERIFY(shown->isVisible());
        } else {
            app.window->resize(view == "wide" ? 1300 : view == "medium" ? 900 : 480, 800);
        }
        QTest::qWait(150);
        const auto drop = [&](const QMimeData &data) {
            const QPoint at(shown->width() / 2, shown->height() / 2);
            QDragEnterEvent enter(at, Qt::CopyAction, &data, Qt::LeftButton, {});
            QCoreApplication::sendEvent(shown, &enter);
            QDropEvent fall(at, Qt::CopyAction, &data, Qt::LeftButton, {});
            QCoreApplication::sendEvent(shown, &fall);
        };
        QMimeData address, text, prose, magnet;
        address.setUrls({QUrl(web.url + "/rss")});
        text.setText(" " + web.url + "/two\n");
        prose.setText("What was marked in a page, " + web.url + "/three");
        drop(address);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 1, 10000);
        drop(text);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 2, 10000);
        drop(prose);
        const QString link = "magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&dn=A%20%26%20B";
        magnet.setUrls({QUrl(link)});
        QTRY_COMPARE(app.backend.findChildren<QProcess *>().size(), 0);
        drop(magnet);
        QQuickItem *no = nullptr;
        QTRY_VERIFY((no = saying(shown->contentItem(), app.translator.translate("Main", "Cancel"))));
        auto *consent = app.window->findChild<QObject *>("consent");
        QVERIFY(consent);
        QCOMPARE(QUrl(consent->property("src").toString()), QUrl(link));
        // Nothing is fetched before the answer, nor after a no.
        QCOMPARE(app.backend.findChildren<QProcess *>().size(), 0);
        QTest::qWait(400);
        press(no);
        QTRY_VERIFY(!consent->property("visible").toBool());
        QCOMPARE(app.backend.findChildren<QProcess *>().size(), 0);
        QVERIFY(!web.asked.contains("/three"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void aNewerNameForAMarkIsTakenOver() {
        Stage app;
        QVERIFY(app.ready());
        const QString path = app.dir.filePath("a.txt");
        write(path, "Text");
        app.backend.run("scan", path);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 1, 10000);
        const QVariantMap locator{{"locations", QVariantMap{{"progression", 0.5}}}};
        app.backend.save("marks" + path, QString::fromUtf8(QJsonDocument(QJsonArray{QJsonObject{{"id", "m"}, {"updated", 5}, {"page", 0}, {"start", 1}, {"end", 3},
            {"offset", 0.1}, {"label", "Old"}, {"locator", QJsonObject::fromVariantMap(locator)}}}).toJson()));
        const QVariantMap newer{{"updated", 9}, {"kind", "highlight"}, {"label", "New"}, {"locator", locator}};
        QMetaObject::invokeMethod(app.window, "applySync", Q_ARG(QVariant, QVariant(QVariantMap{{"synced",
            QVariantList{QVariantMap{{"key", path}, {"marks", QVariantMap{{"m", newer}}}}}}})));
        const auto mark = QJsonDocument::fromJson(app.backend.get("marks" + path, "").toByteArray()).array().first().toObject();
        QCOMPARE(mark["updated"].toInt(), 9);
        QCOMPARE(mark["label"].toString(), QString("New"));
        QCOMPARE(mark["end"].toInt(), 3);
    }

    // A catalog browsed, and a file fetched from its address, by hand.
    void booksAreFetchedFromCatalogsAndAddresses_data() {
        QTest::addColumn<QString>("view");
        for (const char *view : {"wide", "medium", "narrow", "compact"})
            QTest::newRow(view) << view;
    }
    void booksAreFetchedFromCatalogsAndAddresses() {
        QFETCH(QString, view);
        QTemporaryDir home;
        const QByteArray before = qgetenv("HOME"), config = qgetenv("XDG_CONFIG_HOME");
        qputenv("HOME", home.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", home.filePath("config").toUtf8());
        const auto back = qScopeGuard([&] { qputenv("HOME", before); qputenv("XDG_CONFIG_HOME", config); });
        QVERIFY(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation).startsWith(home.path()));
        QProcess zip;
        zip.start("python3", {"-c", R"(import sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'w') as z:
    z.writestr('META-INF/container.xml', '<container><rootfile full-path="b.opf"/></container>')
    z.writestr('b.opf', '<package><item id="c" href="c.xhtml"/><itemref idref="c"/></package>')
    z.writestr('c.xhtml', '<p>The snow lay deep.</p>'))", home.filePath("b.epub")});
        QVERIFY(zip.waitForFinished() && zip.exitCode() == 0);
        QFile epub(home.filePath("b.epub"));
        QVERIFY(epub.open(QIODevice::ReadOnly));
        Web web;
        web.pages["/file"] = epub.readAll();
        web.pages["/opds"] = R"(<feed xmlns="http://www.w3.org/2005/Atom"><entry><title>Nye bøker</title><link href="new" type="application/atom+xml;profile=opds-catalog"/></entry></feed>)";
        web.pages["/new"] = R"(<feed xmlns="http://www.w3.org/2005/Atom"><entry><title>Snow &amp; ice</title><author><name>Ada Berg</name></author><link rel="http://opds-spec.org/acquisition/open-access" href="/file" type="application/epub+zip"/></entry></feed>)";
        web.pages["/En%20bok.txt?key=1"] = "A text from a server.";

        Stage app;
        QVERIFY(app.ready());
        QQuickWindow *shown = app.window;
        if (view == "compact") {
            QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, true));
            shown = app.window->findChild<QQuickWindow *>("pocket");
            QTRY_VERIFY(shown->isVisible());
        } else {
            app.window->resize(view == "wide" ? 1300 : view == "medium" ? 900 : 480, 800);
        }
        QTest::qWait(150);
        const auto tap = [&](const QString &text) {
            QPointF place;
            int still = 0;
            QQuickItem *target = nullptr;
            if (!QTest::qWaitFor([&] {
                    target = saying(shown->contentItem(), text);
                    const auto now = target ? target->mapToScene({0, 0}) : QPointF(-1, -1);
                    still = target && now == place ? still + 1 : 0;
                    place = now;
                    return still > 12;
                }, 10000))
                return false;
            press(target);
            return true;
        };
        auto *link = app.window->findChild<QObject *>("link");
        const auto ask = [&](int kind, const QString &address) {
            // A sheet on its way out still has the keys.
            QTest::qWait(400);
            QTest::keyClick(shown, Qt::Key_L, Qt::ControlModifier);
            if (!QTest::qWaitFor([&] { return link->property("opened").toBool(); }))
                return false;
            // Back to the kind that is wanted. Choosing it leads to the address again.
            for (int i = 3; i > kind; --i)
                QTest::keyClick(shown, Qt::Key_Backtab, Qt::ShiftModifier);
            QTest::keyClick(shown, Qt::Key_Space);
            for (const QChar c : address)
                QTest::keyClick(shown, c.toLatin1());
            QTest::keyClick(shown, Qt::Key_Return);
            return QTest::qWaitFor([&] { return !link->property("visible").toBool(); });
        };
        QVERIFY(ask(2, web.url + "/opds"));
        QVERIFY2(tap(QString::fromUtf8("→ Nye bøker")), qPrintable(web.asked.join(' ')));
        QVERIFY(tap(QString::fromUtf8("Snow & ice · EPUB")));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 1, 10000);
        auto row = app.backend.library()[0].toMap();
        QCOMPARE(row["title"].toString(), QString("Snow & ice"));
        QCOMPARE(row["author"].toString(), QString("Ada Berg"));
        QVERIFY(row["key"].toString().startsWith(home.path()));
        QTRY_VERIFY(app.backend.property("working").toStringList().isEmpty());
        QVERIFY(ask(0, web.url + "/En%20bok.txt?key=1"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 2, 10000);
        QCOMPARE(app.backend.library()[0].toMap()["title"].toString(), QString("En bok"));
        QTRY_VERIFY(app.window->findChild<QObject *>("serverDesk")->property("idle").toBool());
        // What was fetched can be read.
        auto *shelf = item(shown->contentItem(), "shelf");
        QTest::keyClick(shown, Qt::Key_1, Qt::ControlModifier);
        QTRY_COMPARE(shelf->property("count").toInt(), 2);
        QTest::qWait(400);
        for (int i = 0; i < 2; ++i) {
            QQuickItem *line = nullptr;
            QMetaObject::invokeMethod(shelf, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, line), Q_ARG(int, i));
            QVERIFY(line);
            press(line);
            QTRY_VERIFY_WITH_TIMEOUT(app.window->property("doc").toMap()["count"].toInt() > 0, 10000);
            const auto text = app.window->property("doc").toMap()["chunks"].toStringList().join(' ');
            QVERIFY2(text.contains("snow lay deep") || text.contains("from a server"), qPrintable(text));
            QTest::keyClick(shown, Qt::Key_Escape);
            QTRY_VERIFY(app.window->property("book").isNull() || !app.window->property("book").toMap().contains("key"));
            QTest::qWait(400);
        }
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void removingStopsTheSoundAndCanBeUndone() {
        FakeWorker worker(answers());
        FakeFfmpeg broken("exit 1\n");
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.window->setProperty("muteForTest", true));
        const QString path = app.dir.filePath("Talk.wav");
        QVERIFY(writeTone(path, {{60, 0.5}}));
        QVERIFY(fetch(app, worker, {media("a", 1), media(path, 1, {{"path", path}, {"title", "Talk"}}), media("c", 1)}));
        QCOMPARE(app.backend.library().size(), 3);
        QTest::keyClick(app.window, Qt::Key_2, Qt::ControlModifier);
        auto *shelf = app.find("shelf");
        QTRY_VERIFY(shelf->hasActiveFocus());
        const auto before = keysOf(app.backend.library());
        const int place = keysOf(app.window->property("items")).indexOf(path);
        QVERIFY(shelf->setProperty("currentIndex", place));
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(app.window->property("mediaDuration").toDouble() > 50000, 10000);
        QTRY_VERIFY(app.window->property("mediaPosition").toDouble() > 0);
        auto *dialog = app.window->findChild<QObject *>("nowPlaying");
        QMetaObject::invokeMethod(dialog, "close");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        const auto playing = [&] { return app.window->property("track").toMap()["key"].toString(); };
        QCOMPARE(playing(), path);
        QVERIFY(QMetaObject::invokeMethod(shelf, "forceActiveFocus"));
        QTest::keyClick(app.window, Qt::Key_Delete);
        QTRY_COMPARE(app.backend.library().size(), 2);
        QCOMPARE(playing(), QString());
        auto *undo = app.find("undo");
        QVERIFY(undo);
        QTRY_VERIFY(undo->isVisible());
        QVERIFY(undo->height() >= 44);
        QTest::qWait(50);
        press(undo);
        QTRY_COMPARE(keysOf(app.backend.library()), before);
        QTRY_VERIFY(!undo->isVisible());

        // The keyboard does the same, also after the note has left.
        QVERIFY(QMetaObject::invokeMethod(shelf, "forceActiveFocus"));
        QVERIFY(shelf->setProperty("currentIndex", 0));
        QTest::keyClick(app.window, Qt::Key_Delete);
        QTRY_COMPARE(app.backend.library().size(), 2);
        QVERIFY(app.window->setProperty("message", ""));
        QTest::keyClick(app.window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(keysOf(app.backend.library()), before);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void aShowCanBeLeftAndComesBackWhole() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVariantList rows;
        for (int i = 0; i < 6; ++i)
            rows << media("e" + QString::number(i), 2, {{"feed", i % 2 ? "https://one" : "https://two"}, {"author", i % 2 ? "One" : "Two"}});
        QVERIFY(fetch(app, worker, rows));
        const auto before = keysOf(app.backend.library());
        QVERIFY(QMetaObject::invokeMethod(app.window, "unfollow", Q_ARG(QVariant, "https://one")));
        QTRY_COMPARE(keysOf(app.backend.library()), QStringList({"e0", "e2", "e4"}));
        QTest::keyClick(app.window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(keysOf(app.backend.library()), before);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void aNewLookKeepsWhatWasKnown() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        // The second is named by a catalog, and its file knows no name.
        QImage(8, 8, QImage::Format_RGB32).save(app.dir.filePath("c.png"));
        const QString cover = "file://" + app.dir.filePath("c.png");
        QVERIFY(fetch(app, worker, {media("/x/first.txt", 0), media("/x/plain.txt", 0, {{"title", "The Real Name"}, {"author", "Writer"}, {"cover", cover}}), media("/x/last.txt", 0)}, "acquire"));
        const auto order = keysOf(app.backend.library());
        const auto plain = [&] { return app.backend.library().at(order.indexOf("/x/plain.txt")).toMap(); };
        const auto bare = media("/x/plain.txt", 0, {{"title", "plain"}, {"author", "x"}, {"cover", ""}});
        QVERIFY(fetch(app, worker, {bare}, "scan"));
        QCOMPARE(keysOf(app.backend.library()), order);
        QCOMPARE(plain()["title"].toString(), QString("The Real Name"));
        QCOMPARE(plain()["author"].toString(), QString("Writer"));
        QCOMPARE(plain()["cover"].toString(), cover);
        // A file that knows its own name may still correct it.
        auto told = bare;
        told["title"] = "Told By The File";
        QVERIFY(fetch(app, worker, {told}, "scan"));
        QCOMPARE(plain()["title"].toString(), QString("Told By The File"));

        // But never what someone wrote.
        QVERIFY(QMetaObject::invokeMethod(app.window, "editDetails", Q_ARG(QVariant, plain())));
        auto *details = app.window->findChild<QObject *>("details");
        QVERIFY(details);
        QTRY_VERIFY(details->property("opened").toBool());
        for (const char key : {'M', 'i', 'n', 'e'})
            QTest::keyClick(app.window, key);
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_COMPARE(plain()["title"].toString(), QString("Mine"));
        QTRY_VERIFY(!details->property("visible").toBool());
        QVERIFY(fetch(app, worker, {told}, "scan"));
        QCOMPARE(plain()["title"].toString(), QString("Mine"));
        QCOMPARE(keysOf(app.backend.library()), order);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void titlesAndCoversAreFoundOnline() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QImage(80, 120, QImage::Format_RGB32).save(app.dir.filePath("c.png"));
        const QString cover = "file://" + app.dir.filePath("c.png");
        QVERIFY(fetch(app, worker, {media("/x/plain.txt", 0, {{"title", "plain"}}), media("/x/Saga/01.wav", 1), media("/x/Saga/02.wav", 1), media("/x/Saga/Other.wav", 1)}));
        const auto row = [&](const QString &key) { return app.backend.library().at(keysOf(app.backend.library()).indexOf(key)).toMap(); };
        const auto say = [&](const QString &op, const QJsonObject &data) {
            write(worker.dir.filePath(op + ".json"), QJsonDocument(data).toJson(QJsonDocument::Compact));
        };
        const QJsonObject hit{{"title", "The Real Name"}, {"author", "Writer"}, {"year", "2001"}, {"origin", "Apple Books"}, {"thumb", cover}, {"pictures", QJsonArray{"https://example.org/a.jpg"}}};
        say("lookup", {{"answers", QJsonArray{hit}}, {"asked", QJsonObject{{"title", "plain"}, {"author", ""}}}});
        say("cover", {{"cover", cover}});

        QVERIFY(QMetaObject::invokeMethod(app.window, "lookUp", Q_ARG(QVariant, row("/x/plain.txt"))));
        auto *sheet = app.window->findChild<QObject *>("lookup");
        QVERIFY(sheet);
        auto *hits = app.find("lookupHits");
        QTRY_COMPARE(hits->property("count").toInt(), 1);
        QCOMPARE(app.find("lookupWords")->property("text").toString(), QString("plain"));
        QTRY_VERIFY(hits->hasActiveFocus());
        QTRY_VERIFY(sheet->property("opened").toBool());
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_COMPARE(row("/x/plain.txt")["cover"].toString(), cover);
        QCOMPARE(row("/x/plain.txt")["title"].toString(), QString("The Real Name"));
        QCOMPARE(row("/x/plain.txt")["author"].toString(), QString("Writer"));
        QTRY_VERIFY(!sheet->property("visible").toBool());

        // The file is looked at again, and knows less.
        QVERIFY(fetch(app, worker, {media("/x/plain.txt", 0, {{"title", "Other"}, {"cover", "file:///gone.jpg"}})}, "scan"));
        QCOMPARE(row("/x/plain.txt")["title"].toString(), QString("The Real Name"));
        QCOMPARE(row("/x/plain.txt")["cover"].toString(), cover);

        // An audiobook in many files keeps their names, and leaves its neighbour alone.
        QVERIFY(QMetaObject::invokeMethod(app.window, "lookUp", Q_ARG(QVariant, row("/x/Saga/01.wav"))));
        QTRY_COMPARE(hits->property("count").toInt(), 1);
        QTRY_VERIFY(sheet->property("opened").toBool());
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_COMPARE(row("/x/Saga/02.wav")["cover"].toString(), cover);
        QCOMPARE(row("/x/Saga/01.wav")["title"].toString(), QString("Title /x/Saga/01.wav"));
        QVERIFY(row("/x/Saga/Other.wav")["cover"].toString().isEmpty());
        QTRY_VERIFY(!sheet->property("visible").toBool());
        QMetaObject::invokeMethod(app.window, "takeBack");
        QVERIFY(row("/x/Saga/02.wav")["cover"].toString().isEmpty());
        QVERIFY(!row("/x/Saga/02.wav").contains("picked"));

        // Nothing found is said, and closes nothing.
        say("lookup", {{"answers", QJsonArray{}}, {"asked", QJsonObject{{"title", "x"}, {"author", ""}}}});
        QVERIFY(QMetaObject::invokeMethod(app.window, "lookUp", Q_ARG(QVariant, row("/x/Saga/Other.wav"))));
        QTRY_VERIFY(app.find("lookupNote")->property("text").toString().startsWith("No matches"));
        say("lookup", {{"error", "Network is unreachable"}});
        QVERIFY(QMetaObject::invokeMethod(sheet, "send"));
        QTRY_COMPARE(app.find("lookupNote")->property("text").toString(), QString("No connection to the internet"));
        QVERIFY(sheet->property("visible").toBool());
        QMetaObject::invokeMethod(sheet, "close");
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // Only what is asked for online gets a name, and whatever is missing, the
    // call goes on to FFmpeg as it came.
    void streamsSayWhoAsksAndTheRestIsLeftAlone() {
        static QByteArray named, opened;
        static void *with;
        const auto open = [](void **, const char *url, const void *, void **options) { opened = url; with = options; return 7; };
        const auto set = [](void **, const char *key, const char *value, int) { named += QByteArray(key) + "=" + value; return 0; };
        void *options = nullptr;
        const auto call = [&](const Caller &caller, const char *url, void **given) {
            named = opened = QByteArray();
            with = nullptr;
            return caller("Bookiro/1", nullptr, url, nullptr, given);
        };
        const Caller whole{open, set};
        for (const char *url : {"http://a/b.mp3", "HTTPS://a/b.mp3"}) {
            QCOMPARE(call(whole, url, &options), 7);
            QCOMPARE(named, "user_agent=Bookiro/1");
            QCOMPARE(opened, url);
            QCOMPARE(with, &options);
        }
        for (const char *url : {"file:///a.mp3", "/http/a.mp3", "httpx://a", "rtsp://a", ""}) {
            QCOMPARE(call(whole, url, &options), 7);
            QCOMPARE(named, "");
            QCOMPARE(opened, url);
        }
        QCOMPARE(call(whole, nullptr, &options), 7);
        QCOMPARE(call(whole, "http://a", nullptr), 7);
        QCOMPARE(named, "");
        QCOMPARE(call(Caller{open, nullptr}, "http://a", &options), 7);
        QCOMPARE(opened, "http://a");
        QCOMPARE(call(Caller{}, "http://a", &options), -38);
        QCOMPARE(named, "");
    }

    // In a button, toggle() is the button's own and never the window's, and no
    // warning is given. So nothing in the window may be called what a control
    // already has.
    void namesAreNotTakenByControls() {
        Stage app;
        QVERIFY(app.ready());
        QSet<QByteArray> taken;
        for (const auto &type : {"AbstractButton", "Button", "MenuItem", "CheckBox", "ComboBox", "Label", "TextField", "TextArea", "Menu", "Dialog", "Popup",
                                 "ScrollBar", "Slider", "ItemDelegate", "ListView", "GridView", "Flickable", "Image", "TextEdit", "MouseArea", "Loader", "Timer", "Shortcut"}) {
            QQmlComponent component(&app.engine);
            component.setData(QByteArray("import QtQuick\nimport QtQuick.Controls.Material\n") + type + "{}", {});
            const std::unique_ptr<QObject> object(component.create());
            QVERIFY2(object, type);
            for (const auto *meta = object->metaObject(); meta; meta = meta->superClass()) {
                for (int i = meta->propertyOffset(); i < meta->propertyCount(); ++i) taken << meta->property(i).name();
                for (int i = meta->methodOffset(); i < meta->methodCount(); ++i) taken << meta->method(i).name();
            }
        }
        QVERIFY(taken.contains("toggle"));
        const auto *own = app.window->metaObject();
        for (int i = own->propertyOffset(); i < own->propertyCount(); ++i)
            QVERIFY2(!taken.contains(own->property(i).name()), own->property(i).name());
        for (int i = own->methodOffset(); i < own->methodCount(); ++i)
            if (own->method(i).methodType() == QMetaMethod::Slot || own->method(i).methodType() == QMetaMethod::Method)
                QVERIFY2(!taken.contains(own->method(i).name()), own->method(i).name());
    }
    // Every line of the menu, under a real pointer.
    void theMenuOfAnItemDoesWhatItSays() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(fetch(app, worker, {media("/x/a.txt", 0), media("/x/b.txt", 0)}, "acquire"));
        const auto choose = [&](const QString &text) {
            QMetaObject::invokeMethod(app.window, "ask", Q_ARG(QVariant, app.backend.library().first()), Q_ARG(QVariant, QVariant::fromValue(app.window->contentItem())), Q_ARG(QVariant, 300), Q_ARG(QVariant, 200));
            auto *menu = app.window->findChild<QObject *>("itemMenu");
            if (!menu || !QTest::qWaitFor([&] { return menu->property("opened").toBool(); })) return false;
            QList<QQuickItem *> lines{menu->property("contentItem").value<QQuickItem *>()};
            for (int i = 0; i < lines.size(); ++i) lines += lines[i]->childItems();
            for (auto *line : std::as_const(lines)) {
                if (line->property("text").toString() != text || line->metaObject()->indexOfSignal("triggered()") < 0) continue;
                press(line);
                return QTest::qWaitFor([&] { return !menu->property("visible").toBool(); });
            }
            return false;
        };
        QVERIFY(choose("Mark as finished"));
        QCOMPARE(app.backend.get("progress/x/a.txt", "").toString(), QString("✓"));
        QVERIFY(choose("Edit title and creator…"));
        QTRY_VERIFY(app.window->findChild<QObject *>("details")->property("opened").toBool());
        QMetaObject::invokeMethod(app.window->findChild<QObject *>("details"), "reject");
        QTRY_VERIFY(!app.window->findChild<QObject *>("details")->property("visible").toBool());
        QVERIFY(choose("Find title and cover online…"));
        QTRY_VERIFY(app.window->findChild<QObject *>("lookup")->property("opened").toBool());
        QMetaObject::invokeMethod(app.window->findChild<QObject *>("lookup"), "close");
        QTRY_VERIFY(!app.window->findChild<QObject *>("lookup")->property("visible").toBool());
        QVERIFY(choose("Remove from library"));
        QCOMPARE(app.backend.library().size(), 1);
        write(worker.dir.filePath("read.json"), "{\"chunks\":[\"Some text\"],\"count\":1,\"images\":[],\"files\":[0]}");
        QVERIFY(choose("Read"));
        QTRY_COMPARE(app.window->property("book").toMap()["key"].toString(), QString("/x/b.txt"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }
    static void buttons(QQuickItem *from, QList<QQuickItem *> &found) {
        if (!from->isVisible()) return;
        auto *label = from->property("contentItem").value<QQuickItem *>();
        const QString glyph = label ? label->property("text").toString() : QString();
        if (from->metaObject()->indexOfSignal("clicked()") >= 0 && (glyph == QStringLiteral("󰏤") || glyph == QStringLiteral("󰐊") || from->property("text").toString() == QStringLiteral("󰏤") || from->property("text").toString() == QStringLiteral("󰐊"))) found << from;
        for (auto *child : from->childItems()) buttons(child, found);
    }
    // The button itself, under a real pointer, wherever it is shown.
    void playButtonWorksInEveryView() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("muteForTest", true);
        const QString path = app.dir.filePath("Talk.wav");
        QVERIFY(writeTone(path, {{60, 0.5}}));
        QVERIFY(fetch(app, worker, {media("p1", 2, {{"feed", "https://f"}, {"source", QUrl::fromLocalFile(path).toString()}})}));
        const auto playing = [&] { return app.window->property("playState").toString() == "Playing"; };
        for (const auto &view : {QByteArray("wide"), QByteArray("medium"), QByteArray("narrow"), QByteArray("compact")}) {
            app.window->resize(view == "wide" ? 1300 : view == "medium" ? 900 : 480, 700);
            if (view == "compact") QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, true));
            QTest::qWait(200);
            QMetaObject::invokeMethod(app.window, "openItem", Q_ARG(QVariant, app.backend.library().first()));
            QTRY_VERIFY(playing());
            QTest::qWait(700);
            auto *sheet = app.window->findChild<QObject *>("nowPlaying");
            for (bool open : {true, false}) {
                QMetaObject::invokeMethod(sheet, open ? "open" : "close");
                QTest::qWait(600);
                auto *home = view == "compact" ? app.window->findChild<QQuickWindow *>("pocket") : app.window;
                QList<QQuickItem *> found;
                buttons(home->contentItem(), found);
                QVERIFY2(!found.isEmpty(), view);
                for (auto *button : found) {
                    const QPoint at = button->mapToScene({button->width() / 2, button->height() / 2}).toPoint();
                    const bool was = playing();
                    // What lies under an open sheet is not to be reached.
                    if (open && button->height() < 60) continue;
                    for (int press = 1; press < 3; ++press) {
                        QTest::mouseMove(home, at);
                        QTest::mouseClick(home, Qt::LeftButton, {}, at);
                        QTRY_COMPARE(playing(), press % 2 ? !was : was);
                    }
                }
            }
            QMetaObject::invokeMethod(app.window, "closePlayer");
        }
    }

    // Asks the real catalogs, so only when told to: a folder of books to look up.
    void realBooksAreFoundOnline() {
        const QString folder = qEnvironmentVariable("BOOKIRO_TEST_ONLINE");
        if (folder.isEmpty()) QSKIP("Set BOOKIRO_TEST_ONLINE to a folder of books");
        const auto keep = [&](Stage &app, const QString &name) {
            if (const QString out = qEnvironmentVariable("BOOKIRO_TEST_STILLS"); !out.isEmpty()) app.window->grabWindow().save(out + '/' + name);
        };
        Stage app;
        QVERIFY(app.ready());
        app.backend.run("scan", folder);
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend.library().isEmpty(), 10000);
        app.window->resize(1100, 800);
        QMetaObject::invokeMethod(app.window, "lookUp", Q_ARG(QVariant, app.backend.library().first()));
        auto *hits = app.find("lookupHits");
        QTRY_VERIFY_WITH_TIMEOUT(hits->property("count").toInt() > 0, 30000);
        QTest::qWait(3000);
        keep(app, "found.png");
        app.window->resize(420, 640);
        QTest::qWait(500);
        keep(app, "narrow.png");
        QMetaObject::invokeMethod(app.window->findChild<QObject *>("lookup"), "close");
        app.window->resize(1100, 800);
        QMetaObject::invokeMethod(app.window, "lookUpAll", Q_ARG(QVariant, false));
        QTRY_VERIFY_WITH_TIMEOUT(app.window->property("offerUndo").toBool(), 60000);
        QTest::qWait(1000);
        keep(app, "all.png");
        for (const auto &row : app.backend.library()) {
            const QImage cover(QUrl(row.toMap()["cover"].toString()).toLocalFile());
            QVERIFY2(cover.height() >= 700, qPrintable(row.toMap()["title"].toString()));
            qInfo() << row.toMap()["title"].toString() << row.toMap()["author"].toString() << cover.size();
        }
    }

    void allThatLacksANameIsLookedUpAtOnce() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        const QVariantList two{media("/x/a.txt", 0), media("/x/b.txt", 0)};
        const auto titles = [&] { QStringList all; for (const auto &row : app.backend.library()) all << row.toMap()["title"].toString(); return all; };
        write(worker.dir.filePath("lookups.json"), "{\"found\":1,\"total\":2}\n{\"looked\":\"/x/a.txt\",\"details\":[{\"key\":\"/x/a.txt\",\"title\":\"Found\",\"edited\":true}]}\n{\"finished\":true}");
        // Nobody is asked before someone has said so.
        QVERIFY(fetch(app, worker, two, "scan"));
        QTest::qWait(300);
        QCOMPARE(titles().first(), QString("Title /x/a.txt"));
        QMetaObject::invokeMethod(app.window, "lookUpAll", Q_ARG(QVariant, false));
        QTRY_COMPARE(titles().first(), QString("Found"));
        QCOMPARE(titles().last(), QString("Title /x/b.txt"));
        QTRY_VERIFY(app.window->property("offerUndo").toBool());
        QMetaObject::invokeMethod(app.window, "takeBack");
        QCOMPARE(titles().first(), QString("Title /x/a.txt"));
        QVERIFY(!app.backend.library().first().toMap().contains("edited"));

        // Once said, new books are looked up on their own.
        QVERIFY(app.window->setProperty("lookOnline", true));
        write(worker.dir.filePath("lookups.json"), "{\"looked\":\"/x/c.txt\",\"details\":[{\"key\":\"/x/c.txt\",\"title\":\"Third\",\"edited\":true}]}\n{\"finished\":true}");
        QVERIFY(fetch(app, worker, {media("/x/c.txt", 0)}, "scan"));
        QTRY_VERIFY(titles().contains("Third"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void finishedCanBeSetHiddenAndTakenBack() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(fetch(app, worker, {media("f1", 1), media("f2", 1), media("f3", 0)}));
        const QString pos = "{\"updated\":1000,\"ms\":30000,\"duration\":60000,\"finished\":false}";
        app.backend.save("progressf1", "0:30");
        app.backend.save("audiof1", 30000);
        app.backend.save("posf1", pos);
        QTest::keyClick(app.window, Qt::Key_2, Qt::ControlModifier);
        const auto shown = [&] { return keysOf(app.window->property("items")); };
        QTRY_COMPARE(shown(), QStringList({"f1", "f2"}));
        const auto stamp = [&] { return QJsonDocument::fromJson(app.backend.get("posf1", "").toString().toUtf8()).object(); };
        QVERIFY(QMetaObject::invokeMethod(app.window, "setFinished", Q_ARG(QVariant, media("f1", 1)), Q_ARG(QVariant, true)));
        QCOMPARE(app.backend.get("progressf1", "").toString(), QString("✓"));
        QVERIFY(stamp()["finished"].toBool());
        const double marked = stamp()["updated"].toDouble();
        QVERIFY(marked > 1000);

        auto *hide = app.find("hideDone");
        QVERIFY(hide && hide->isVisible());
        press(hide);
        QTRY_COMPARE(shown(), QStringList({"f2"}));
        // A search still finds it.
        QVERIFY(app.find("search")->setProperty("text", "f1"));
        QTRY_COMPARE(shown(), QStringList({"f1"}));
        QVERIFY(app.find("search")->setProperty("text", ""));
        QVERIFY(QMetaObject::invokeMethod(app.find("shelf"), "forceActiveFocus"));
        QTest::keyClick(app.window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(shown(), QStringList({"f1", "f2"}));
        QCOMPARE(app.backend.get("audiof1", 0).toInt(), 30000);
        QCOMPARE(app.backend.get("progressf1", "").toString(), QString("0:30"));
        QCOMPARE(stamp()["ms"].toInt(), 30000);
        QVERIFY(!stamp()["finished"].toBool());
        // Newer than the mark, so another device takes it back as well.
        QVERIFY(stamp()["updated"].toDouble() > marked);

        // With everything finished, the empty shelf offers the way out.
        for (const char *key : {"f1", "f2"})
            QVERIFY(QMetaObject::invokeMethod(app.window, "setFinished", Q_ARG(QVariant, media(key, 1)), Q_ARG(QVariant, true)));
        QTRY_VERIFY(shown().isEmpty());
        auto *way = app.find("emptyAction");
        QVERIFY(way);
        QTRY_VERIFY(way->isVisible());
        QTest::qWait(50);
        press(way);
        QTRY_COMPARE(shown().size(), 2);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void habitsOutliveTheWindow() {
        {
            Stage app;
            QVERIFY(app.ready());
            QVERIFY(QMetaObject::invokeMethod(app.find("sorter"), "activated", Q_ARG(int, 3)));
            QVERIFY(app.window->setProperty("pace", 1.5));
            QTest::qWait(50);
        }
        Stage app;
        QVERIFY(app.ready());
        const auto reset = qScopeGuard([&] {
            app.window->setProperty("pace", 1);
            app.window->setProperty("order", 0);
        });
        QCOMPARE(app.find("sorter")->property("currentIndex").toInt(), 3);
        QCOMPARE(app.window->property("pace").toDouble(), 1.5);
        auto *speed = app.window->findChild<QObject *>("speed");
        QVERIFY(speed);
        QCOMPARE(speed->property("text").toString(), QString("1.5×"));
        // Last opened first.
        FakeWorker worker(answers());
        QVERIFY(fetch(app, worker, {media("h1", 1), media("h2", 1), media("h3", 1)}));
        QVERIFY(app.window->setProperty("activity", QStringList{"h3", "h2"}));
        QTRY_COMPARE(keysOf(app.window->property("items")), QStringList({"h3", "h2", "h1"}));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void workInTheBackgroundLeavesTheUserAlone() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        const QVariantList episodes{media("p1", 2, {{"feed", "https://f"}}), media("p2", 2, {{"feed", "https://f"}})};
        QVERIFY(fetch(app, worker, {media("b1", 0), media("b2", 0), media("b3", 0)}, "acquire"));
        QVERIFY(fetch(app, worker, episodes));
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        auto *search = app.find("search");
        QVERIFY(search->setProperty("text", "b"));
        QVERIFY(fetch(app, worker, QVariantList{media("p3", 2, {{"feed", "https://f"}})} + episodes));
        QCOMPARE(app.window->property("tab").toInt(), 0);
        QCOMPARE(search->property("text").toString(), QString("b"));
        QCOMPARE(app.backend.library().size(), 6);
        QTRY_COMPARE(app.window->property("message").toString(), QString("1 added"));
        const auto order = keysOf(app.window->property("items"));
        QImage(8, 8, QImage::Format_RGB32).save(app.dir.filePath("new.png"));
        const QString cover = "file://" + app.dir.filePath("new.png");
        write(worker.dir.filePath("cover.json"), QJsonDocument(QJsonObject{{"cover", cover}}).toJson(QJsonDocument::Compact));
        app.backend.run("cover", "{\"keys\":[\"b2\"],\"names\":null,\"pictures\":[]}");
        const auto covers = [&] { QStringList all; for (const auto &row : app.backend.library()) all << row.toMap()["cover"].toString(); return all; };
        QTRY_VERIFY(covers().contains(cover));
        QCOMPARE(app.window->property("tab").toInt(), 0);
        QCOMPARE(search->property("text").toString(), QString("b"));
        QCOMPARE(keysOf(app.window->property("items")), order);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // Apple takes some twenty questions a minute, so a large library takes hours.
    void lookingUpAllLastsAsLongAsItMovesOn() {
        FakeWorker worker("for i in range(8):\n    print(json.dumps({'found': i + 1, 'total': 8}), flush=True)\n    time.sleep(.5)\n"
                          "print(json.dumps({'finished': True}), flush=True)\n");
        Backend backend;
        QSignalSpy results(&backend, &Backend::result);
        QSignalSpy failures(&backend, &Backend::failed);
        backend.run("lookups", "{}");
        auto *limit = backend.findChild<QTimer *>();
        QVERIFY(limit);
        // One book can wait a minute for its turn, and then for slow servers.
        QVERIFY(limit->interval() >= 300000);
        limit->start(2000);
        QTRY_COMPARE_WITH_TIMEOUT(results.size() + failures.size(), 9, 15000);
        QVERIFY(results.last()[2].toMap()["finished"].toBool());
    }
    // One transfer runs at a time, so one that is stuck or refused must give way.
    void aTransferCanNotHoldTheQueue() {
        FakeWorker worker("open(here + '/asked', 'a').write(job['src'] + '\\n')\n"
                          "if job['src'] == 'magnet:silent': time.sleep(60)\n"
                          "if job['src'] == 'magnet:large': print(json.dumps({'error': 'This transfer is too large'}), flush=True)\n"
                          "else:\n"
                          "    for i in range(12):\n        print(json.dumps({'progress': i / 12, 'rate': 0}), flush=True)\n        time.sleep(.1)\n"
                          "    print(json.dumps({'rows': []}), flush=True)\n");
        Stage app;
        QVERIFY(app.ready());
        // Another test may have left something in the queue.
        QVERIFY(app.window->setProperty("pending", QStringList{}));
        // The worker tells every second how far it is. Silence ends it, a slow one goes on.
        app.backend.patience = 800;
        const auto asked = [&] {
            QFile file(worker.dir.filePath("asked"));
            return file.open(QIODevice::ReadOnly) ? file.readAll().simplified() : QByteArray();
        };
        for (const char *src : {"magnet:silent", "magnet:large", "magnet:good"})
            QVERIFY(QMetaObject::invokeMethod(app.window, "queueTorrent", Q_ARG(QVariant, src)));
        const auto queue = [&] { return app.window->property("pending").value<QJSValue>().toVariant().toStringList(); };
        QTRY_COMPARE_WITH_TIMEOUT(asked(), QByteArray("magnet:silent magnet:large magnet:good"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(queue().size(), 2, 10000);
        QVERIFY(!queue().contains("magnet:good"));
        // Those that failed wait for a hand, and are not tried over and over.
        QTest::qWait(1500);
        QCOMPARE(asked(), QByteArray("magnet:silent magnet:large magnet:good"));
        QCOMPARE(app.window->property("transfer").toString(), QString());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        // And one that talks for ever has an end as well.
        QVERIFY(app.backend.findChildren<QTimer *>().isEmpty());
        app.backend.run("torrent", "magnet:good");
        int longest = 0;
        for (const auto *limit : app.backend.findChildren<QTimer *>()) longest = qMax(longest, limit->interval());
        QCOMPARE(longest, 25 * 3600000);
    }
    void largeTransfersAreNotCutOff() {
        FakeWorker worker("time.sleep(30)\n");
        for (const QString op : {"acquire", "offline"}) {
            Backend backend;
            backend.run(op, "{}");
            QVERIFY(backend.findChild<QTimer *>()->interval() >= 3600000);
        }
    }
    void aLongImportTellsHowFarItIs() {
        FakeWorker worker("print(json.dumps({'found': 42}), flush=True)\n"
                          "while not os.path.exists(here + '/go'): time.sleep(.02)\n"
                          "print(json.dumps({'rows': []}), flush=True)\n");
        Stage app;
        QVERIFY(app.ready());
        auto *busy = app.find("busy");
        QVERIFY(busy && !busy->isVisible());
        app.backend.run("scan", "/x");
        QTRY_VERIFY(busy->isVisible());
        QTRY_VERIFY(busy->property("text").toString().contains("42"));
        write(worker.dir.filePath("go"), "");
        QTRY_VERIFY(!busy->isVisible());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void everyMistakeIsToldInTheReadersLanguage() {
        QFile script(":/worker.py");
        QVERIFY(script.open(QIODevice::ReadOnly));
        const auto source = QString::fromUtf8(script.readAll());
        // Inside the sync files only, where a bad entry is skipped in silence.
        const QStringList silent{"Empty locator", "Not a regular file", "Unsupported sync file", "Invalid number", "Invalid fraction", "Invalid time", "Invalid mark", "Invalid device"};
        QStringList reasons{"HTTP Error 404: Not Found", "HTTP Error 500: Oh no", "Install ffmpeg to use this", "No such file or directory: %1 a.epub", "Only the first 20000 files were added"};
        static const QRegularExpression raised("ValueError\\((['\"])(.+?)\\1(\\+(?:path\\.name|left\\[0\\]))?");
        for (auto it = raised.globalMatch(source); it.hasNext();) {
            const auto one = it.next();
            if (!silent.contains(one.captured(2)))
                reasons << one.captured(2) + (one.captured(3).isEmpty() ? "" : "a.epub");
        }
        QVERIFY(reasons.size() > 25);
        for (const char *language : {"no", "da"}) {
            Stage app;
            QVERIFY(app.ready());
            write(app.dir.filePath("language"), language);
            Translator translator(app.dir.filePath("language"));
            QCoreApplication::installTranslator(&translator);
            const auto reset = qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
            for (const auto &reason : std::as_const(reasons)) {
                emit app.backend.failed(reason, "scan");
                const auto told = app.window->property("message").toString();
                QVERIFY2(!told.isEmpty() && told != reason, qPrintable(reason));
            }
            emit app.backend.failed("No such file or directory: %1 a.epub", "scan");
            QVERIFY(app.window->property("message").toString().endsWith("%1 a.epub"));
            // And the way out of a dialog.
            QVERIFY(QMetaObject::invokeMethod(app.window, "editDetails", Q_ARG(QVariant, media("x", 0))));
            auto *form = app.window->findChild<QObject *>("details");
            QVERIFY(form);
            QTRY_VERIFY(form->property("opened").toBool());
            QStringList texts;
            for (auto *button : app.window->findChildren<QQuickItem *>())
                if (button->inherits("QQuickAbstractButton") && button->isVisible())
                    texts << button->property("text").toString();
            QVERIFY2(!texts.contains("Cancel"), qPrintable(texts.join(", ")));
            QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        }
    }

    void episodesAreAListWithDayAndLength() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const auto day = qint64(86400000);
        const QVariantMap feed{{"feed", "https://f"}};
        auto old = media("old", 2, feed), young = media("young", 2, feed);
        old["date"] = now - 400 * day;
        young["date"] = now;
        young["length"] = 75 * 60000;
        QVERIFY(fetch(app, worker, {old, young}));
        QVERIFY(app.window->setProperty("grid", true));
        QTest::keyClick(app.window, Qt::Key_3, Qt::ControlModifier);
        auto *shelf = app.find("shelf");
        QTRY_COMPARE(keysOf(app.window->property("items")), QStringList({"young", "old"}));
        QTRY_COMPARE(shelf->property("cellWidth").toDouble(), shelf->width());
        QVariant about;
        QVERIFY(QMetaObject::invokeMethod(app.window, "aboutOf", Q_RETURN_ARG(QVariant, about), Q_ARG(QVariant, young)));
        QCOMPARE(about.toString(), QString("Today  ·  1 h 15 min  ·  Someone"));
        // Books keep their covers.
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        QTRY_VERIFY(shelf->property("cellWidth").toDouble() < 400);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void everyShelfIsLeftWhereItWas() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVariantList rows;
        for (int i = 0; i < 90; ++i)
            rows << media("s" + QString::number(i), i % 2);
        QVERIFY(fetch(app, worker, rows, "acquire"));
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        auto *shelf = app.find("shelf");
        QTRY_COMPARE(shelf->property("count").toInt(), 45);
        QVERIFY(shelf->setProperty("currentIndex", 30));
        QTRY_VERIFY(shelf->property("contentY").toDouble() > 500);
        QTest::qWait(400);
        // The view may count from another zero once the cells have changed size.
        const auto at = [&] { return shelf->property("contentY").toDouble() - shelf->property("originY").toDouble(); };
        const double top = at();
        QTest::keyClick(app.window, Qt::Key_2, Qt::ControlModifier);
        QTRY_COMPARE(shelf->property("currentIndex").toInt(), 0);
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        QTRY_COMPARE(shelf->property("currentIndex").toInt(), 30);
        QTest::qWait(400);
        QVERIFY2(qAbs(at() - top) < 5, qPrintable(QString("%1, was %2").arg(at()).arg(top)));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void aSearchPointsToTheOtherShelves() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(fetch(app, worker, {media("moon", 1), media("sun", 0)}, "acquire"));
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        auto *search = app.find("search");
        QVERIFY(search->setProperty("text", " MOON "));
        auto *chips = app.find("chips");
        QVERIFY(chips);
        QTRY_VERIFY(chips->isVisible());
        QTRY_COMPARE(chips->property("count").toInt(), 1);
        QQuickItem *chip = nullptr;
        QVERIFY(QMetaObject::invokeMethod(chips, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, chip), Q_ARG(int, 0)));
        QVERIFY(chip);
        QTest::qWait(50);
        press(chip);
        QTRY_COMPARE(app.window->property("tab").toInt(), 1);
        QTRY_COMPARE(keysOf(app.window->property("items")), QStringList({"moon"}));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void buttonsFitAFingerAndHaveNames() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(fetch(app, worker, {media("n1", 1), media("n2", 0), media("n3", 2, {{"feed", "https://f"}})}, "acquire"));
        QVERIFY(app.window->setProperty("track", media("n1", 1)));
        static const QRegularExpression letters("\\p{L}{2,}");
        for (const QSize &size : {QSize(1300, 800), QSize(480, 674), QSize(400, 600)}) {
            app.window->resize(size);
            for (int page = 0; page < 5; ++page) {
                QVERIFY(QMetaObject::invokeMethod(app.window, "visit", Q_ARG(QVariant, page)));
                QTest::qWait(80);
                for (auto *button : app.window->findChildren<QQuickItem *>()) {
                    if (!button->inherits("QQuickAbstractButton") || !button->isVisible() || button->width() < 1)
                        continue;
                    const auto *access = QAccessible::queryAccessibleInterface(button);
                    const auto name = access ? access->text(QAccessible::Name) : QString();
                    const auto what = QString("%1 px, page %2: \"%3\" %4x%5").arg(size.width()).arg(page).arg(name).arg(button->width()).arg(button->height());
                    QVERIFY2(name.contains(letters), qPrintable(what));
                    QVERIFY2(button->width() >= 43.5 && button->height() >= 43.5, qPrintable(what));
                    const auto left = button->mapToScene({0, 0}).x();
                    if (!button->parentItem()->parentItem()->inherits("QQuickListView"))
                        QVERIFY2(left > -1 && left + button->width() < size.width() + 1, qPrintable(what));
                }
            }
        }
        QVERIFY(app.window->setProperty("track", QVariant::fromValue(nullptr)));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

private:
    // Plays a file of its own, without the large player in the way.
    static bool play(Stage &app, const QVariantMap &row, int least) {
        app.window->setProperty("muteForTest", true);
        app.window->setProperty("pace", 1);
        // A file's own chapters are looked for meanwhile, and would replace a test's.
        const auto playing = app.window->property("track").value<QJSValue>().toVariant().toMap()["key"];
        const bool looked = row["kind"].toInt() == 1 && playing != row["key"];
        QSignalSpy found(&app.backend, &Backend::result), missed(&app.backend, &Backend::failed);
        QMetaObject::invokeMethod(app.window, "openItem", Q_ARG(QVariant, row));
        const auto done = [&] {
            for (const auto &one : found) if (one[0] == "chapters" && one[1] == row["key"]) return true;
            for (const auto &one : missed) if (one[1] == "chapters") return true;
            return false;
        };
        if (looked && !QTest::qWaitFor(done, 20000)) return false;
        if (!QTest::qWaitFor([&] { return app.window->property("mediaDuration").toDouble() > least && app.window->property("mediaPosition").toDouble() > 0; }, 10000))
            return false;
        auto *dialog = app.window->findChild<QObject *>("nowPlaying");
        QMetaObject::invokeMethod(dialog, "close");
        return QTest::qWaitFor([&] { return !dialog->property("visible").toBool(); }, 3000);
    }
    static void bed(Stage &app, int pick) { QMetaObject::invokeMethod(app.window, "bed", Q_ARG(QVariant, pick)); }
    static void seek(Stage &app, double ms) { QMetaObject::invokeMethod(app.window, "seekTo", Q_ARG(QVariant, ms)); }
    static bool sounding(Stage &app) { return app.window->property("playState") == "Playing"; }
    static double left(Stage &app) { return app.window->property("sleepLeft").toDouble(); }
    static double volume(Stage &app) { return app.window->findChild<QObject *>("output")->property("volume").toDouble(); }
    static void touch(QQuickItem *target, QPointingDevice *screen) {
        const QPoint at = target->mapToScene({target->width() / 2, target->height() / 2}).toPoint();
        QTest::touchEvent(target->window(), screen).press(0, at, target->window());
        QTest::qWait(30);
        QTest::touchEvent(target->window(), screen).release(0, at, target->window());
    }
    static QQuickItem *entry(QObject *menu, const QString &text) {
        for (int i = 0; i < menu->property("count").toInt(); ++i) {
            QQuickItem *found = nullptr;
            QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem *, found), Q_ARG(int, i));
            if (found && found->isVisible() && found->property("text") == text)
                return found;
        }
        return nullptr;
    }

private slots:
    void sleepsAtTheEndOfTheChapter() {
        FakeWorker worker(answers());
        FakeFfmpeg broken("exit 1\n");
        Stage app;
        QVERIFY(app.ready());
        const QString path = app.dir.filePath("Tape.wav");
        QVERIFY(writeTone(path, {{90, 0.5}}));
        QVERIFY(play(app, media(path, 1), 80000));
        QTest::qWait(100);
        QVERIFY(app.window->setProperty("chapters", QVariantList{QVariantMap{{"ms", 0}, {"name", "Part"}}, QVariantMap{{"ms", 20000}, {"name", "Part"}}, QVariantMap{{"ms", 40000}, {"name", "Part"}}}));
        bed(app, -1);
        QTRY_VERIFY(left(app) > 15000 && left(app) < 20000);
        // Twice the speed is half the time.
        QVERIFY(app.window->setProperty("pace", 2));
        QTRY_VERIFY_WITH_TIMEOUT(left(app) > 5000 && left(app) < 10000, 3000);
        // A pause holds it.
        QMetaObject::invokeMethod(app.window, "playPause");
        QTRY_VERIFY(!sounding(app));
        const double held = left(app);
        QTest::qWait(1300);
        QCOMPARE(left(app), held);
        // Moved past the end while paused: the end of that chapter counts.
        seek(app, 25000);
        QMetaObject::invokeMethod(app.window, "playPause");
        QTRY_VERIFY(sounding(app));
        QTRY_VERIFY(left(app) > 5000 && left(app) <= 7500);
        // And while it plays, both ways.
        seek(app, 50000);
        QTRY_VERIFY_WITH_TIMEOUT(left(app) > 15000 && left(app) <= 20000, 3000);
        seek(app, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(left(app) > 5000 && left(app) <= 7500, 3000);
        QVERIFY(sounding(app));
        QCOMPARE(app.window->property("sleepPick").toInt(), -1);
        // One more chapter, from the note, goes through the first end.
        // It waits for other words to be read first.
        QVERIFY(app.window->setProperty("message", ""));
        auto *more = app.find("undo");
        QTRY_VERIFY_WITH_TIMEOUT(more->isVisible(), 3000);
        QVERIFY(more->height() >= 44);
        QCOMPARE(more->property("text").toString(), QString("One more chapter"));
        QTest::qWait(50);
        press(more);
        QTRY_VERIFY(!more->isVisible() || left(app) > 10000);
        QCOMPARE(app.window->property("sleepEnds").toInt(), 2);
        QTRY_VERIFY(left(app) > 9000 && left(app) <= 17500);
        seek(app, 18500);
        QTRY_VERIFY_WITH_TIMEOUT(app.window->property("mediaPosition").toDouble() > 20200, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(app.window->property("sleepEnds").toInt(), 1, 2000);
        QVERIFY(sounding(app));
        // The next end is the last, and the sound goes down before it.
        seek(app, 37000);
        QTRY_VERIFY_WITH_TIMEOUT(volume(app) < 0.5, 4000);
        QTRY_VERIFY_WITH_TIMEOUT(!sounding(app), 4000);
        QTRY_VERIFY(qAbs(app.window->property("mediaPosition").toDouble() - 40000) < 100);
        QCOMPARE(app.window->property("sleepPick").toInt(), 0);
        QVERIFY(volume(app) < 0.5);
        QMetaObject::invokeMethod(app.window, "playPause");
        QTRY_VERIFY(sounding(app));
        QTRY_COMPARE(volume(app), 1.0);
        QVERIFY(app.window->setProperty("pace", 1));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // What the shelf does by key belongs to the shelf, and starts at the book just read.
    void theShelfWaitsWhileABookIsOpen_data() {
        QTest::addColumn<bool>("grid");
        QTest::newRow("grid") << true;
        QTest::newRow("list") << false;
    }
    void theShelfWaitsWhileABookIsOpen() {
        QFETCH(bool, grid);
        Stage app;
        QVERIFY(app.ready());
        for (int i = 1; i <= 10; ++i) {
            app.backend.run("scan", app.novel(QString("Novel %1").arg(i), 80));
            QTRY_VERIFY_WITH_TIMEOUT(!app.window->property("book").toMap().isEmpty(), 8000);
            QMetaObject::invokeMethod(app.window, "leave");
        }
        QVERIFY(app.window->setProperty("grid", grid));
        QVERIFY(app.window->setProperty("bookMode", 1));
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        auto *shelf = app.find("shelf");
        QTRY_VERIFY(shelf->hasActiveFocus());
        QTRY_COMPARE(app.backend.library().size(), 10);
        const auto current = [&] { return keysOf(app.window->property("items")).value(shelf->property("currentIndex").toInt()); };
        const auto reading = [&] { return app.window->property("book").toMap()["key"].toString(); };
        QVERIFY(shelf->setProperty("currentIndex", 0));
        QTest::keyClick(app.window, Qt::Key_Delete);
        QTRY_COMPARE(app.backend.library().size(), 9);

        const QString wanted = keysOf(app.window->property("items")).at(2);
        QQuickItem *cell = nullptr;
        QTRY_VERIFY(QMetaObject::invokeMethod(shelf, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, cell), Q_ARG(int, 2)) && cell);
        // Partly out of view, it stays so.
        if (grid) {
            app.window->resize(480, 674);
            QTRY_VERIFY(shelf->property("contentHeight").toDouble() > shelf->height() + 30);
            QTest::qWait(100);
            QVERIFY(shelf->setProperty("contentY", 30));
        }
        const double top = shelf->property("contentY").toDouble();
        QTest::qWait(50);
        press(cell);
        // At once, and when it lies open.
        for (int i = 0; i < 2; ++i) {
            QTRY_COMPARE(reading(), wanted);
            QTest::keyClick(app.window, Qt::Key_Delete);
            QTest::keyClick(app.window, Qt::Key_Z, Qt::ControlModifier);
            QTest::qWait(50);
            QCOMPARE(app.backend.library().size(), 9);
            QTRY_VERIFY(app.words().size() > 20 && app.find("book")->property("counted").toBool());
        }
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_COMPARE(reading(), QString());
        QTRY_VERIFY(shelf->hasActiveFocus());
        QTest::qWait(400);
        QCOMPARE(shelf->property("contentY").toDouble(), top);
        QCOMPARE(current(), wanted);
        // Now they act again, the undo first.
        QTest::keyClick(app.window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(app.backend.library().size(), 10);
        QCOMPARE(current(), wanted);
        QTest::keyClick(app.window, Qt::Key_Delete);
        QTRY_COMPARE(app.backend.library().size(), 9);
        QVERIFY(!keysOf(app.backend.library()).contains(wanted));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void sleepsWhileABookIsRead() {
        FakeFfmpeg broken("exit 1\n");
        Stage app;
        QVERIFY(app.ready());
        const QString path = app.dir.filePath("Tape.wav");
        QVERIFY(writeTone(path, {{90, 0.5}}));
        QVERIFY(play(app, media(path, 1), 80000));
        QTest::qWait(100);
        // Chosen before the chapters are known, it still ends with the chapter.
        seek(app, 5000);
        bed(app, -1);
        QTRY_VERIFY(left(app) > 60000);
        QVERIFY(app.window->setProperty("chapters", QVariantList{QVariantMap{{"ms", 0}, {"name", "Part"}}, QVariantMap{{"ms", 20000}, {"name", "Part"}}, QVariantMap{{"ms", 40000}, {"name", "Part"}}}));
        QTRY_VERIFY(left(app) > 0 && left(app) <= 15000);
        QCOMPARE(app.window->property("sleepPick").toInt(), -1);
        bed(app, 0);
        QMetaObject::invokeMethod(app.window->findChild<QObject *>("nowPlaying"), "close");
        QVERIFY(app.openNovel(app.novel("Novel", 300)));
        QVERIFY(sounding(app));
        QVERIFY(app.window->setProperty("message", ""));
        seek(app, 5000);
        bed(app, -1);
        QTRY_VERIFY(left(app) > 10000 && left(app) <= 15000);
        // The note is over the page, and one press or key gives another chapter.
        auto *more = app.find("undo");
        QTRY_VERIFY_WITH_TIMEOUT(more->isVisible(), 3000);
        QCOMPARE(more->property("text").toString(), QString("One more chapter"));
        const int page = app.leaf();
        QTest::qWait(50);
        press(more);
        QTRY_COMPARE(app.window->property("sleepEnds").toInt(), 2);
        QCOMPARE(app.leaf(), page);
        bed(app, -1);
        QTRY_COMPARE(app.window->property("sleepEnds").toInt(), 1);
        QTest::keyClick(app.window, Qt::Key_J, Qt::ControlModifier);
        QTRY_COMPARE(app.window->property("sleepEnds").toInt(), 2);
        // The pages turn as before, and the end of a chapter stops the sound only.
        QTest::keyClick(app.window, Qt::Key_Right);
        QTRY_COMPARE(app.leaf(), page + 2);
        seek(app, 37000);
        bed(app, -1);
        QTRY_VERIFY_WITH_TIMEOUT(volume(app) < 0.5, 4000);
        QTRY_VERIFY_WITH_TIMEOUT(!sounding(app), 4000);
        QTRY_VERIFY(qAbs(app.window->property("mediaPosition").toDouble() - 40000) < 100);
        QCOMPARE(app.leaf(), page + 2);
        QVERIFY(!app.window->property("book").toMap().isEmpty());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void sleepsBeforeTheNextFile() {
        FakeWorker worker(answers());
        FakeFfmpeg broken("exit 1\n");
        Stage app;
        QVERIFY(app.ready());
        const QString one = app.dir.filePath("Tape 1.wav"), two = app.dir.filePath("Tape 2.wav"), three = app.dir.filePath("Tape 3.wav");
        for (const auto &path : {one, two, three})
            QVERIFY(writeTone(path, {{4, 0.5}}));
        QVERIFY(fetch(app, worker, {media(one, 1), media(two, 1), media(three, 1)}));
        const auto playing = [&] { return app.window->property("track").toMap()["key"].toString(); };
        QVERIFY(play(app, media(one, 1), 3000));
        bed(app, -1);
        QTest::keyClick(app.window, Qt::Key_J, Qt::ControlModifier);
        QCOMPARE(app.window->property("sleepEnds").toInt(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), two, 9000);
        auto *dialog = app.window->findChild<QObject *>("nowPlaying");
        QMetaObject::invokeMethod(dialog, "close");
        QTRY_COMPARE_WITH_TIMEOUT(app.window->property("sleepPick").toInt(), 0, 9000);
        QTest::qWait(300);
        QCOMPARE(playing(), two);
        QVERIFY(!sounding(app));
        QVERIFY(volume(app) < 0.5);
        // In the morning it goes on, not back.
        QTest::keyClick(app.window, Qt::Key_Space, Qt::ControlModifier);
        QTRY_COMPARE(playing(), three);
        QTRY_VERIFY(sounding(app));
        QCOMPARE(volume(app), 1.0);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void sleepsAfterAWhileOrAnEpisode() {
        FakeFfmpeg broken("exit 1\n");
        Stage app;
        QVERIFY(app.ready());
        const QString path = app.dir.filePath("Talk.wav");
        QVERIFY(writeTone(path, {{60, 0.5}}));
        app.backend.save("offlinetalk", QUrl::fromLocalFile(path).toString());
        QVERIFY(play(app, media("talk", 2, {{"feed", "https://f"}}), 50000));
        bed(app, 15);
        QCOMPARE(left(app), 900000.0);
        QMetaObject::invokeMethod(app.window, "playPause");
        QTRY_VERIFY(!sounding(app));
        QVERIFY(app.window->setProperty("sleepLeft", 6000));
        QTest::qWait(1300);
        QCOMPARE(left(app), 6000.0);
        QMetaObject::invokeMethod(app.window, "playPause");
        auto *more = app.find("undo");
        QTRY_VERIFY(more->isVisible());
        QCOMPARE(more->property("text").toString(), QString("15 more minutes"));
        QTRY_VERIFY(volume(app) < 0.5);
        // In a narrow window it stays clear of the player.
        app.window->resize(480, 674);
        QTRY_COMPARE(app.window->width(), 480);
        QTest::qWait(100);
        for (auto *each : items(app.window->contentItem(), "sleep"))
            if (each->isVisible())
                QVERIFY(more->mapToScene({0, more->height()}).y() <= each->mapToScene({0, 0}).y());
        std::unique_ptr<QPointingDevice> screen(QTest::createTouchDevice());
        touch(more, screen.get());
        QTRY_VERIFY(left(app) > 890000);
        QCOMPARE(volume(app), 1.0);
        QVERIFY(app.window->setProperty("sleepLeft", 1000));
        QTRY_VERIFY_WITH_TIMEOUT(!sounding(app), 4000);
        QCOMPARE(app.window->property("sleepPick").toInt(), 0);
        QMetaObject::invokeMethod(app.window, "playPause");
        QTRY_COMPARE(volume(app), 1.0);

        // The same key inside the large player.
        auto *dialog = app.window->findChild<QObject *>("nowPlaying");
        QMetaObject::invokeMethod(dialog, "open");
        QTRY_VERIFY(dialog->property("opened").toBool());
        bed(app, 15);
        QTest::keyClick(app.window, Qt::Key_J, Qt::ControlModifier);
        QTRY_VERIFY(left(app) > 1700000);
        QVERIFY(left(app) <= 1800000);
        QMetaObject::invokeMethod(dialog, "close");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // Nothing follows an episode, so there is nothing more to offer.
        bed(app, -1);
        QTest::keyClick(app.window, Qt::Key_J, Qt::ControlModifier);
        QCOMPARE(app.window->property("sleepEnds").toInt(), 1);
        seek(app, 57500);
        QTRY_VERIFY_WITH_TIMEOUT(volume(app) < 0.5, 4000);
        QVERIFY(!more->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(app.window->property("sleepPick").toInt(), 0, 6000);
        QVERIFY(!sounding(app));
        QMetaObject::invokeMethod(app.window, "closePlayer");
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // The add dialog, with keys and in every size.
    void sourcesFitAndAct() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        auto *link = app.window->findChild<QObject *>("link");
        QVERIFY(link);
        for (const QSize size : {QSize(1440, 900), QSize(480, 674), QSize(360, 500)}) {
            app.window->setMinimumSize({360, 460});
            app.window->resize(size);
            QTRY_COMPARE(app.window->size(), size);
            QTest::keyClick(app.window, Qt::Key_L, Qt::ControlModifier);
            QTRY_VERIFY(link->property("opened").toBool());
            const double x = link->property("x").toDouble(), y = link->property("y").toDouble();
            QVERIFY(x >= 0 && y >= 0);
            QVERIFY(x + link->property("width").toDouble() <= size.width() && y + link->property("height").toDouble() <= size.height());
            QTest::keyClick(app.window, Qt::Key_Escape);
            QTRY_VERIFY(!link->property("visible").toBool());
        }
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // The add menu is made on the first click, and takes keys from then on.
    void theAddMenuOpensAndChooses() {
        Stage app;
        QVERIFY(app.ready());
        QQuickItem *add = nullptr;
        for (auto *each : app.window->findChildren<QQuickItem *>())
            if (each->isVisible() && each->inherits("QQuickAbstractButton") && each->property("text") == "Add")
                add = each;
        QVERIFY(add);
        press(add);
        QObject *menu = nullptr;
        QTRY_VERIFY((menu = app.window->property("adding").value<QObject *>()) && menu->property("opened").toBool());
        QVERIFY(entry(menu, "Downloads") && entry(menu, "Files") && entry(menu, "Server"));
        if (const auto to = qEnvironmentVariable("BOOKIRO_SHOTS"); !to.isEmpty()) {
            QTest::qWait(400);
            app.window->grabWindow().save(to + "/add-menu.png");
        }
        for (int i = 0; i < 12 && !entry(menu, "Link")->hasActiveFocus(); ++i)
            QTest::keyClick(app.window, Qt::Key_Down);
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_VERIFY(app.window->findChild<QObject *>("link")->property("opened").toBool());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void newControlsAnswerToTouch() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        app.window->resize(480, 674);
        QVERIFY(fetch(app, worker, {media("t1", 1), media("t2", 1), media("e1", 2, {{"feed", "https://f"}, {"author", "Show"}}), media("e2", 2, {{"feed", "https://f"}, {"author", "Show"}})}));
        std::unique_ptr<QPointingDevice> screen(QTest::createTouchDevice());
        const auto shown = [&] { return keysOf(app.window->property("items")); };
        QObject *menu = nullptr;
        const auto hold = [&](QQuickItem *target) {
            const QPoint at = target->mapToScene({target->width() / 2, target->height() / 2}).toPoint();
            QTest::touchEvent(app.window, screen.get()).press(0, at);
            const bool came = QTest::qWaitFor([&] { return (menu = app.window->findChild<QObject *>("itemMenu")) && menu->property("opened").toBool(); }, 3000);
            QTest::touchEvent(app.window, screen.get()).release(0, at);
            QTest::qWait(50);
            return came && menu->property("visible").toBool();
        };
        const auto row = [&](int index) {
            QQuickItem *found = nullptr;
            QMetaObject::invokeMethod(app.find("shelf"), "itemAtIndex", Q_RETURN_ARG(QQuickItem *, found), Q_ARG(int, index));
            return found;
        };
        QTest::keyClick(app.window, Qt::Key_2, Qt::ControlModifier);
        QTRY_COMPARE(shown().size(), 2);
        QTRY_VERIFY(row(0));
        QTest::qWait(150);
        // Finished, from the menu, then hidden, then back again.
        QVERIFY(hold(row(0)));
        auto *done = entry(menu, "Mark as finished");
        QVERIFY(done && done->height() >= 44);
        touch(done, screen.get());
        QTRY_VERIFY(!menu->property("visible").toBool());
        QTRY_COMPARE(app.backend.get("progresst1", "").toString(), QString("✓"));
        auto *undo = app.find("undo");
        QTRY_VERIFY(undo->isVisible());
        touch(undo, screen.get());
        QTRY_COMPARE(app.backend.get("progresst1", "").toString(), QString());
        QMetaObject::invokeMethod(app.window, "setFinished", Q_ARG(QVariant, media("t1", 1)), Q_ARG(QVariant, true));
        auto *hide = app.find("hideDone");
        QTRY_VERIFY(hide && hide->isVisible());
        QTest::qWait(100);
        touch(hide, screen.get());
        QTRY_COMPARE(shown(), QStringList({"t2"}));
        touch(hide, screen.get());
        QTRY_COMPARE(shown().size(), 2);

        // An episode has its own menu on its row.
        QTest::keyClick(app.window, Qt::Key_3, Qt::ControlModifier);
        QTRY_COMPARE(shown().size(), 2);
        QTRY_VERIFY(row(0));
        QTest::qWait(150);
        QVERIFY(hold(row(0)));
        auto *stop = entry(menu, "Stop following Show");
        QVERIFY(stop && stop->height() >= 44);
        touch(stop, screen.get());
        QTRY_COMPARE(app.backend.library().size(), 2);
        QTRY_VERIFY(undo->isVisible());
        QTest::qWait(50);
        touch(undo, screen.get());
        QTRY_COMPARE(app.backend.library().size(), 4);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void theCompactPanelTakesTheSameKeys() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(fetch(app, worker, {media("p1", 1), media("p2", 1)}));
        QTest::keyClick(app.window, Qt::Key_2, Qt::ControlModifier);
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        panel->requestActivate();
        QTRY_VERIFY(panel->isActive());
        QTest::qWait(150);
        auto *shelf = item(panel->contentItem(), "shelf");
        QVERIFY(shelf && shelf->isVisible());
        QTRY_VERIFY(shelf->hasActiveFocus());
        QVERIFY(shelf->setProperty("currentIndex", 0));
        QTest::keyClick(panel, Qt::Key_Delete);
        QTRY_COMPARE(app.backend.library().size(), 1);
        QTRY_VERIFY(item(panel->contentItem(), "undo")->isVisible());
        QTest::keyClick(panel, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(keysOf(app.backend.library()), QStringList({"p1", "p2"}));
        QTest::keyClick(panel, Qt::Key_Menu);
        auto *menu = app.window->findChild<QObject *>("itemMenu");
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("opened").toBool());
        auto *first = entry(menu, "Mark as finished");
        QVERIFY(first && first->window() == panel);
        const auto top = first->mapToScene({0, 0});
        QVERIFY(top.x() >= 0 && top.x() + first->width() <= panel->width());
        QTest::keyClick(panel, Qt::Key_Down);
        QTest::keyClick(panel, Qt::Key_Down);
        QTest::keyClick(panel, Qt::Key_Return);
        const auto asked = menu->property("row").toMap()["key"].toString();
        QTRY_COMPARE(app.backend.get("progress" + asked, "").toString(), QString("✓"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // The compact window as on Hyprland, where it is moved and resized by orders.
    void thePanelGoesWhereItIsPut_data() {
        QTest::addColumn<bool>("lua");
        QTest::newRow("lua") << true;
        QTest::newRow("classic") << false;
    }
    void thePanelGoesWhereItIsPut() {
        QFETCH(bool, lua);
        Stage app;
        QVERIFY(app.ready());
        auto *placer = app.window->findChild<Panel *>("placer");
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        QVERIFY(placer && panel);
        Hyprland desk;
        desk.panel = panel;
        desk.lua = lua;
        placer->setProperty("places", QVariantMap());
        placer->setProperty("socket", desk.fullServerName());
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        // Below the titlebar, and told before it is shown.
        const QRectF usual(706, 8, 484, 674);
        QVERIFY(desk.orders.value(0).startsWith("eval") && desk.orders[0].contains("size = '484 674', move = '706 38'"));
        const auto shown = [&] { return QString("%1,%2 %3x%4, on the screen %5,%6 %7x%8").arg(placer->place().x()).arg(placer->place().y()).arg(placer->place().width()).arg(placer->place().height())
                .arg(desk.at.x()).arg(desk.at.y()).arg(desk.at.width()).arg(desk.at.height()); };
        const auto is = [&](QRectF wanted) { return placer->place() == wanted && desk.at == wanted.translated(0, 30).toRect() && panel->size() == wanted.size().toSize(); };
        QTRY_VERIFY2(is(usual), qPrintable(shown()));
        QTRY_COMPARE(panel->title(), QString("Bookiro"));
        QTest::qWait(400);
        auto *stage = item(panel->contentItem(), "stage");
        QCOMPARE(stage->size(), usual.size());

        // A finger is counted from where the window was when it came down.
        std::unique_ptr<QPointingDevice> screen(QTest::createTouchDevice());
        const auto drag = [&](QPointF from, QPointF by) {
            QTest::touchEvent(panel, screen.get()).press(1, from.toPoint(), panel);
            QTest::qWait(30);
            for (int i = 1; i <= 5; ++i) {
                QTest::touchEvent(panel, screen.get()).move(1, (from + by * i / 5).toPoint(), panel);
                QTest::qWait(5);
            }
            QTest::touchEvent(panel, screen.get()).release(1, (from + by).toPoint(), panel);
            QTest::qWait(450);
        };
        const auto spot = [&](const char *name) {
            auto *found = item(panel->contentItem(), name);
            return found ? found->mapToScene({found->width() / 2, found->height() / 2}) : QPointF();
        };
        drag({200, 14}, {-400, 60});
        QVERIFY2(is(usual.translated(-400, 60)), qPrintable(shown()));
        // Never off the screen.
        drag({200, 14}, {-900, -300});
        QVERIFY2(is({0, 0, 484, 674}), qPrintable(shown()));
        drag({200, 14}, {200, 100});
        QVERIFY2(is({200, 100, 484, 674}), qPrintable(shown()));
        // It glides by itself again when it is let go.
        QVERIFY(desk.orders.last().contains(lua ? "prop = 'no_anim', value = '0'" : "no_anim 0"));

        // Every edge and corner moves alone.
        const struct { const char *name; QPointF by; QMarginsF grows; } edges[] = {
            {"edgeLeft", {-60, 0}, {60, 0, 0, 0}}, {"edgeRight", {60, 0}, {0, 0, 60, 0}},
            {"edgeTop", {0, -60}, {0, 60, 0, 0}}, {"edgeBottom", {0, 40}, {0, 0, 0, 40}},
            {"edgeTopLeft", {40, 40}, {-40, -40, 0, 0}}, {"edgeTopRight", {-40, 40}, {0, -40, -40, 0}},
        };
        for (const auto &edge : edges) {
            const auto wanted = placer->place().marginsAdded(edge.grows);
            drag(spot(edge.name), edge.by);
            QVERIFY2(is(wanted), qPrintable(QString(edge.name) + ' ' + shown()));
        }
        const auto corner = [&] { return QPointF(panel->width() - 4, panel->height() - 4); };
        auto from = placer->place();
        drag({4, panel->height() - 4.0}, {30, -50});
        QVERIFY2(is(from.adjusted(30, 0, 0, -50)), qPrintable("bottom left " + shown()));
        // No smaller than it can be used, no larger than the screen, and the other side stays.
        from = placer->place();
        drag(corner(), {-900, -900});
        QVERIFY2(is({from.topLeft(), QSizeF(340, 360)}), qPrintable(shown()));
        drag(corner(), {1200, 1200});
        QVERIFY2(is({from.topLeft(), QPointF(1200, 860)}), qPrintable(shown()));
        QCOMPARE(app.backend.get("panelPlaces", {}).toMap().size(), 1);

        // Also with a dialog open, which would otherwise take the press.
        from = placer->place();
        auto *help = app.window->findChild<QObject *>("help");
        QVERIFY(help && QMetaObject::invokeMethod(help, "open"));
        QTRY_VERIFY(help->property("opened").toBool());
        drag(corner(), {-100, -80});
        QVERIFY2(is(from.adjusted(0, 0, -100, -80)), qPrintable(shown()));
        QMetaObject::invokeMethod(help, "close");
        QTRY_VERIFY(!help->property("visible").toBool());

        // Twice on the header puts it back.
        for (int i = 0; i < 2; ++i) {
            QTest::touchEvent(panel, screen.get()).press(1, {200, 14}, panel);
            QTest::touchEvent(panel, screen.get()).release(1, {200, 14}, panel);
            QTest::qWait(30);
        }
        QTRY_VERIFY2(is(usual), qPrintable(shown()));

        // The same by the keyboard.
        QTest::qWait(450);
        const auto alt = Qt::ControlModifier | Qt::AltModifier;
        QTest::keyClick(panel, Qt::Key_Left, alt);
        QTRY_VERIFY2(is(usual.translated(-24, 0)), qPrintable(shown()));
        QTest::keyClick(panel, Qt::Key_Down, alt);
        QTRY_VERIFY2(is(usual.translated(-24, 24)), qPrintable(shown()));
        QTest::keyClick(panel, Qt::Key_Up, alt | Qt::ShiftModifier);
        QTRY_VERIFY2(is({682, 32, 484, 650}), qPrintable(shown()));
        QTest::keyClick(panel, Qt::Key_Home, alt);
        QTRY_VERIFY2(is(usual), qPrintable(shown()));

        // Moved by the desktop, without a word, it still comes back where it was left.
        QTest::qWait(400);
        const QRectF kept(300, 90, 484, 674);
        desk.put(kept.translated(0, 30).toRect());
        QTest::keyClick(panel, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(app.window->isVisible() && !panel->isVisible());
        QTRY_COMPARE(stage->size(), QSizeF(app.window->size()));
        desk.at = {};
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        QTRY_VERIFY2(is(kept), qPrintable(shown()));

        // Snapped to a half of the screen, that is not the size to come back to.
        QTest::qWait(400);
        desk.put({10, 40, 585, 840});
        QTest::qWait(500);
        QCOMPARE(placer->place(), QRectF(10, 10, 585, 840));
        QTest::keyClick(panel, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(!panel->isVisible());
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        QTRY_VERIFY2(is(kept), qPrintable(shown()));

        // Its screen is pulled out, and Hyprland leaves it beside the one there is.
        QTest::qWait(400);
        desk.at.moveTo(1190, 38);
        emit qApp->screenRemoved(nullptr);
        QTRY_VERIFY2(is(kept), qPrintable(shown()));

        // Wide, the panel has the sidebar. It is held by that, and that leads out of it.
        QTest::qWait(400);
        desk.put({0, 60, 1150, 800});
        QTest::qWait(500);
        drag(spot("sideHandle"), {0, -25});
        QVERIFY2(desk.at.topLeft() == QPoint(0, 35), qPrintable(shown()));
        auto *expand = item(panel->contentItem(), "sideCompact");
        QVERIFY(expand && expand->isVisible());
        QTest::mouseClick(panel, Qt::LeftButton, {}, expand->mapToScene({expand->width() / 2, expand->height() / 2}).toPoint());
        QTRY_VERIFY(app.window->isVisible() && !panel->isVisible());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // The bar button is pressed for a panel that is somewhere on the desktop.
    void theBarButtonBringsThePanelForward() {
        Stage app;
        QVERIFY(app.ready());
        auto *placer = app.window->findChild<Panel *>("placer");
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        Hyprland desk;
        desk.panel = panel;
        placer->setProperty("places", QVariantMap());
        placer->setProperty("socket", desk.fullServerName());
        QSignalSpy dismissed(placer, &Panel::dismissed);
        const auto button = [&] {
            desk.orders.clear();
            QMetaObject::invokeMethod(app.window, "present", Q_ARG(QVariant, true));
            QTest::qWait(100);
        };
        button();
        QTRY_VERIFY(panel->isVisible());
        QTest::qWait(400);
        // Behind another window.
        desk.active = "0xb";
        button();
        QCOMPARE(desk.active, QByteArray("0xa"));
        QVERIFY(desk.orders.join().contains("alter_zorder"));
        QVERIFY(panel->isVisible() && dismissed.isEmpty());
        // On another workspace. It comes here, and nobody is sent there.
        desk.current = 3;
        button();
        QCOMPARE(desk.workspace, 3);
        QVERIFY(desk.orders.join().contains("follow = false"));
        QVERIFY(panel->isVisible() && dismissed.isEmpty());
        // Raised from the media keys it is never put away.
        QMetaObject::invokeMethod(app.window, "raiseCurrent");
        QTest::qWait(100);
        QVERIFY(panel->isVisible() && dismissed.isEmpty());
        // In use it is put away, also if the bar has just taken the keyboard.
        desk.active = "";
        placer->front(true);
        QTest::qWait(100);
        QVERIFY(dismissed.isEmpty());
        desk.active = "0xa";
        button();
        QCOMPARE(dismissed.count(), 1);
        QTRY_VERIFY(!panel->isVisible());
    }

    // A Hyprland that doesn't answer, or not in time, does no harm.
    void thePanelOpensWithoutAnAnswer_data() {
        QTest::addColumn<bool>("silent");
        QTest::newRow("gone") << false;
        QTest::newRow("silent") << true;
    }
    void thePanelOpensWithoutAnAnswer() {
        QFETCH(bool, silent);
        Stage app;
        QVERIFY(app.ready());
        auto *placer = app.window->findChild<Panel *>("placer");
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        QLocalServer mute;
        if (silent) QVERIFY(mute.listen(app.dir.filePath("mute")));
        placer->setProperty("socket", app.dir.filePath("mute"));
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        QTest::qWait(900);
        QTest::keyClick(panel, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(!panel->isVisible() && app.window->isVisible());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // From an address to a book in the library, and on to a folder that is followed.
    void aServerIsBrowsed_data() {
        QTest::addColumn<QString>("view");
        for (const auto *view : {"wide", "narrow", "compact"}) QTest::newRow(view) << view;
    }
    void aServerIsBrowsed() {
        QFETCH(QString, view);
        Web web;
        web.pages["/"] = "<a href='../'>up</a><a href='Lyd/'>Lyd/</a><a href='Sult.txt'>Sult.txt</a><a href='notes.xyz'>notes.xyz</a><a href='http://elsewhere.example/a.epub'>a</a>";
        web.pages["/Sult.txt"] = "Det var i den tid";
        web.pages["/Lyd/"] = "<a href='/'>up</a><a href='Del%201%20%23.txt'>Del 1 #.txt</a><a href='Del%202.txt'>Del 2.txt</a>";
        web.pages["/Lyd/Del%201%20%23.txt"] = "En";
        web.pages["/Lyd/Del%202.txt"] = "To";
        QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/Bookiro/Servers").removeRecursively();
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("lookOnline", false);
        auto *desk = app.window->findChild<QObject *>("serverDesk");
        desk->setProperty("servers", QVariantList());
        auto *shown = arranged(app, view);
        QVERIFY(shown);
        const auto shoot = [&](const char *name) {
            if (const auto to = qEnvironmentVariable("BOOKIRO_SHOTS"); !to.isEmpty()) shown->grabWindow().save(to + "/" + view + "-" + name + ".png");
        };
        const auto within = [&](const char *name) { return item(shown->contentItem(), name); };
        const auto rows = [&] { return within("serverFolder")->property("count").toInt(); };
        const auto servers = [&] { return QJsonDocument::fromJson(app.backend.get("servers", "[]").toByteArray()).array(); };
        QMetaObject::invokeMethod(app.window, "browseServer", Q_ARG(QVariant, ""));
        QTRY_VERIFY(within("serverAddress") && within("serverAddress")->hasActiveFocus());
        QTest::qWait(300);
        shoot("form");
        // The address alone is enough.
        for (const QChar c : web.url + "/") QTest::keyClick(shown, c.toLatin1());
        QTest::keyClick(shown, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(rows(), 2, 15000);
        QTRY_VERIFY(within("serverFolder")->hasActiveFocus());
        QTest::qWait(200);
        shoot("folder");
        QCOMPARE(servers().size(), 1);
        // Down to the book, and Enter fetches it. The folder stays in sight.
        QTest::keyClick(shown, Qt::Key_Down);
        QTest::keyClick(shown, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 1, 15000);
        QCOMPARE(app.backend.library().first().toMap()["title"].toString(), QString("Sult"));
        QCOMPARE(app.backend.library().first().toMap()["author"].toString(), QString());
        QTRY_VERIFY(desk->property("idle").toBool());
        QTest::qWait(900);
        shoot("fetched");
        // Into the folder, all of it, and back up to where one was.
        QTest::keyClick(shown, Qt::Key_Up);
        QTest::keyClick(shown, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(rows() == 2 && web.asked.contains("/Lyd/") && within("serverGet")->isVisible(), 15000);
        QTest::qWait(300);
        press(within("serverGet"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 3, 15000);
        QCOMPARE(app.backend.library().first().toMap()["author"].toString(), QString("Lyd"));
        QTRY_VERIFY(desk->property("idle").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!within("serverGet")->isVisible(), 5000);
        // Followed from now on. What comes later is fetched, and only that.
        QTest::qWait(300);
        press(within("serverFollow"));
        QTRY_VERIFY_WITH_TIMEOUT(within("followNew") && within("followNew")->isVisible(), 15000);
        QTest::qWait(200);
        shoot("survey");
        press(within("followNew"));
        QTRY_COMPARE_WITH_TIMEOUT(servers().at(0).toObject().value("follow").toArray().size(), 1, 15000);
        web.pages["/Lyd/"] += "<a href='Del%203.txt'>Del 3.txt</a>";
        web.pages["/Lyd/Del%203.txt"] = "Tre";
        web.asked.clear();
        QMetaObject::invokeMethod(desk, "look", Q_ARG(QVariant, true));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 4, 15000);
        QTRY_VERIFY(!desk->property("looking").toBool());
        QVERIFY(!web.asked.contains("/Lyd/Del%202.txt"));
        within("serverFolder")->forceActiveFocus();
        QTest::keyClick(shown, Qt::Key_Backspace);
        QTRY_COMPARE_WITH_TIMEOUT(within("serverFolder")->property("currentIndex").toInt(), 0, 15000);
        QTRY_COMPARE(rows(), 2);
        // Space selects, and Escape lets go of it. Then it goes up, to the servers, and out.
        QTest::keyClick(shown, Qt::Key_Space);
        QTRY_VERIFY(saying(shown->contentItem(), "Get 1 selected"));
        QTest::keyClick(shown, Qt::Key_Escape);
        QTRY_VERIFY(!saying(shown->contentItem(), "Get 1 selected"));
        QTest::keyClick(shown, Qt::Key_Escape);
        QTRY_VERIFY(within("serverList")->isVisible());
        QTest::qWait(200);
        // The keys reach what the button on the row offers, and all is there again after it.
        QTest::keyClick(shown, Qt::Key_Right);
        QTRY_VERIFY(saying(shown->contentItem(), "Remove this server"));
        QTest::qWait(300);
        shoot("menu");
        QTest::keyClick(shown, Qt::Key_Escape);
        QTest::qWait(500);
        QVERIFY(within("addServer")->isVisible());
        QTRY_VERIFY(within("serverList")->hasActiveFocus());
        shoot("servers");
        QTest::keyClick(shown, Qt::Key_Escape);
        auto *sheet = app.window->findChild<QObject *>("serverSheet");
        QTRY_VERIFY(!sheet->property("visible").toBool());
        // No password, and nothing else that should not be there, is written down.
        QVERIFY(!app.backend.get("servers", "").toString().contains("secret"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        desk->setProperty("servers", QVariantList());
        app.backend.save("servers", "[]");
    }

    // Several are asked for while the first is on its way. Each is seen on its row and in the list of downloads.
    void severalAreFetchedAtOnce_data() { aServerIsBrowsed_data(); }
    void severalAreFetchedAtOnce() {
        QFETCH(QString, view);
        Web web;
        QByteArray index;
        for (const char *name : {"A", "B", "C", "D", "E", "F"}) {
            const QString path = QString("/%1.txt").arg(name);
            index += "<a href='" + path.mid(1).toUtf8() + "'>" + path.mid(1).toUtf8() + "</a>";
            web.pages[path] = QByteArray(400000, name[0]);
            web.slow[path] = 3000;
        }
        web.pages["/"] = index;
        QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/Bookiro/Servers").removeRecursively();
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("lookOnline", false);
        auto *desk = app.window->findChild<QObject *>("serverDesk");
        desk->setProperty("servers", QVariantList());
        app.backend.save("downloads", "[]");
        app.backend.save("downloadsPaused", false);
        auto *shown = arranged(app, view);
        QVERIFY(shown);
        const auto shoot = [&](const char *name) {
            if (const auto to = qEnvironmentVariable("BOOKIRO_SHOTS"); !to.isEmpty()) shown->grabWindow().save(to + "/" + view + "-" + name + ".png");
        };
        const auto within = [&](const char *name) { return item(shown->contentItem(), name); };
        const auto stage = [&](int row) { auto *line = lineOf(within("serverFolder"), row); return line ? line->property("stage").toString() : QString(); };
        const auto about = [&](int row) { return lineOf(within("serverFolder"), row)->property("about").toString(); };
        QMetaObject::invokeMethod(app.window, "browseServer", Q_ARG(QVariant, web.url + "/"));
        QTRY_VERIFY(within("serverAddress") && within("serverAddress")->hasActiveFocus());
        QTest::keyClick(shown, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(within("serverFolder")->property("count").toInt(), 6, 15000);
        QTest::qWait(300);
        // One click each. The mark is there at once, and not when the first is done.
        for (int i = 0; i < 5; ++i) {
            press(lineOf(within("serverFolder"), i));
            QVERIFY2(QStringList({"wait", "run"}).contains(stage(i)), qPrintable(QString::number(i) + stage(i)));
        }
        QCOMPARE(stage(3), QString("wait"));
        QCOMPARE(stage(5), QString("new"));
        // Clicked again it is not fetched twice, and not called off either.
        press(lineOf(within("serverFolder"), 1));
        QCOMPARE(desk->property("total").toInt(), 5);
        QTRY_VERIFY_WITH_TIMEOUT(web.busiest == 3 && about(0).contains('%') && about(1).contains('%') && about(2).contains('%'), 10000);
        shoot("several");
        QVERIFY(within("serverDownloads")->isVisible());
        // The list, over the server.
        press(within("serverDownloads"));
        auto *jobs = app.window->findChild<QObject *>("jobs");
        QTRY_VERIFY(jobs->property("opened").toBool());
        QTRY_COMPARE(within("downloadList")->property("count").toInt(), 5);
        QTRY_VERIFY(within("downloadList")->hasActiveFocus());
        QTest::qWait(200);
        shoot("downloads");
        // Paused, all of them stay where they are. Then on again.
        press(within("downloadsPause"));
        QTRY_COMPARE(desk->property("active").toInt(), 0);
        QCOMPARE(desk->property("behind").toInt() + desk->property("finished").toInt(), 5);
        QTest::qWait(300);
        shoot("paused");
        press(within("downloadsPause"));
        QTRY_VERIFY(desk->property("active").toInt() > 0);
        // The last one is called off with the keyboard.
        QTest::keyClick(shown, Qt::Key_End);
        within("downloadList")->setProperty("currentIndex", 4);
        QTest::keyClick(shown, Qt::Key_Delete);
        QTRY_COMPARE(within("downloadList")->property("count").toInt(), 4);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 4, 20000);
        QTRY_VERIFY(desk->property("idle").toBool());
        QTest::qWait(300);
        shoot("done");
        press(within("downloadsClear"));
        QTRY_COMPARE(desk->property("line").value<QObject *>()->property("count").toInt(), 0);
        QTest::qWait(300);
        shoot("nothing");
        QTest::keyClick(shown, Qt::Key_Escape);
        QTRY_VERIFY(!jobs->property("visible").toBool());
        for (int i = 0; i < 4; ++i) QCOMPARE(stage(i), QString("here"));
        QCOMPARE(stage(4), QString("new"));
        QTest::qWait(400);
        // The menu on a row.
        auto *last = lineOf(within("serverFolder"), 4);
        QTest::mouseClick(shown, Qt::RightButton, {}, last->mapToScene({120, last->height() / 2}).toPoint());
        QTRY_VERIFY(saying(shown->contentItem(), "Select"));
        QTest::qWait(300);
        shoot("row-menu");
        // And not that of the book behind the sheet.
        QVERIFY(!saying(shown->contentItem(), "Remove from library"));
        QVERIFY(tapped(shown, "Get"));
        QTRY_VERIFY(stage(4) == "run");
        press(item(last, "serverRowGet"));
        QTRY_COMPARE(stage(4), QString("new"));
        // Out of the server, it is still told of.
        web.slow["/F.txt"] = 6000;
        QTest::qWait(300);
        press(lineOf(within("serverFolder"), 5));
        QMetaObject::invokeMethod(app.window->findChild<QObject *>("serverSheet"), "close");
        auto *told = view == "wide" ? within("sideDownloads") : within("downloadStrip");
        QTRY_VERIFY(told && told->isVisible());
        QTest::qWait(1500);
        shoot("outside");
        QTRY_VERIFY(desk->property("share").toDouble() > 0);
        // And it is there after Bookiro has been closed.
        QTRY_VERIFY(app.backend.get("downloads", "").toString().contains("F.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 5, 20000);
        // The sidebar keeps what has come in sight, until it is cleared.
        QTRY_COMPARE(told->isVisible(), view == "wide");
        QTRY_COMPARE(app.backend.get("downloads", "").toString(), QString("[]"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        desk->setProperty("servers", QVariantList());
        app.backend.save("servers", "[]");
    }

    // A folder is one line, however much is in it. What fails is told, and can be tried again.
    void aFolderIsOneDownload() {
        Web web;
        web.pages["/"] = "<a href='Lyd/'>Lyd/</a><a href='Sult.txt'>Sult.txt</a>";
        web.pages["/Lyd/"] = "<a href='Inne/'>Inne/</a><a href='1.txt'>1.txt</a><a href='2.txt'>2.txt</a>";
        web.pages["/Lyd/Inne/"] = "<a href='3.txt'>3.txt</a>";
        for (const char *path : {"/Lyd/1.txt", "/Lyd/Inne/3.txt"}) { web.pages[path] = QByteArray(100000, 'x'); web.slow[path] = 1500; }
        QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/Bookiro/Servers").removeRecursively();
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("lookOnline", false);
        auto *desk = app.window->findChild<QObject *>("serverDesk");
        app.backend.save("downloadsPaused", false);
        desk->setProperty("servers", QVariantList());
        auto *shown = arranged(app, "wide");
        const auto within = [&](const char *name) { return item(shown->contentItem(), name); };
        QMetaObject::invokeMethod(app.window, "browseServer", Q_ARG(QVariant, web.url + "/"));
        QTRY_VERIFY(within("serverAddress") && within("serverAddress")->hasActiveFocus());
        QTest::keyClick(shown, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(within("serverFolder")->property("count").toInt(), 2, 15000);
        QTest::qWait(300);
        const auto stage = [&] { return lineOf(within("serverFolder"), 0)->property("stage").toString(); };
        press(item(lineOf(within("serverFolder"), 0), "serverRowGet"));
        QCOMPARE(stage(), QString("look"));
        QTRY_COMPARE_WITH_TIMEOUT(stage(), QString("run"), 10000);
        auto *line = desk->property("line").value<QObject *>();
        QCOMPARE(line->property("count").toInt(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(stage(), QString("fail"), 20000);
        QTRY_COMPARE(app.backend.library().size(), 2);
        QCOMPARE(desk->property("broken").toInt(), 1);
        // It is there now.
        web.pages["/Lyd/2.txt"] = "To";
        press(item(lineOf(within("serverFolder"), 0), "serverRowGet"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 3, 15000);
        QTRY_VERIFY(desk->property("idle").toBool());
        QCOMPARE(desk->property("broken").toInt(), 0);
        QCOMPARE(line->property("count").toInt(), 1);
        QCOMPARE(web.asked.count("/Lyd/1.txt"), 1);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        desk->setProperty("servers", QVariantList());
        app.backend.save("servers", "[]");
    }

    // An episode gets in the same line, and says so where it is listed.
    void anEpisodeIsDownloaded() {
        FakeWorker worker("if job['op'] == 'offline':\n    print(json.dumps(dict(url=json.loads(job['src'])['key'], bytes=400, size=1000, rate=200)), flush=True)\n    time.sleep(2)\n    open(here + '/e.mp3', 'w').write('x')\n    print(json.dumps(dict(offline='file://' + here + '/e.mp3', key=json.loads(job['src'])['key'])), flush=True)\n    sys.exit()\n" + answers());
        Stage app;
        QVERIFY(app.ready());
        app.backend.save("downloadsPaused", false);
        app.window->resize(1300, 800);
        QVERIFY(fetch(app, worker, {media("e1", 2, {{"feed", "https://f"}, {"author", "Show"}})}));
        auto *desk = app.window->findChild<QObject *>("serverDesk");
        const auto row = app.backend.library().first();
        const auto told = [&] { QVariant said; QMetaObject::invokeMethod(app.window, "comingOf", Q_RETURN_ARG(QVariant, said), Q_ARG(QVariant, row)); return said.toString(); };
        QMetaObject::invokeMethod(desk, "episode", Q_ARG(QVariant, row));
        QCOMPARE(desk->property("active").toInt(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(told(), QString("Downloading, 40 %"), 5000);
        QVERIFY(item(app.window->contentItem(), "sideDownloads")->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(desk->property("idle").toBool(), 8000);
        QCOMPARE(desk->property("finished").toInt(), 1);
        QCOMPARE(told(), QString());
        QVariant kept;
        QMetaObject::invokeMethod(app.window, "kept", Q_RETURN_ARG(QVariant, kept), Q_ARG(QVariant, row));
        QVERIFY(kept.toString().endsWith("e.mp3"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // The empty list leads on to the servers, also with the mouse and more than once.
    void theEmptyListLeadsOn() {
        Stage app;
        QVERIFY(app.ready());
        app.window->resize(1300, 800);
        // Settings last from one test to the next.
        qInfo() << "left by others:" << app.window->property("pending").toList().size() << app.backend.get("downloads", "").toString();
        app.window->setProperty("pending", QStringList{});
        auto *jobs = app.window->findChild<QObject *>("jobs"), *sheet = app.window->findChild<QObject *>("serverSheet");
        for (int i = 0; i < 3; ++i) {
            QTest::keyClick(app.window, Qt::Key_D, Qt::ControlModifier | Qt::ShiftModifier);
            QTRY_VERIFY(jobs->property("opened").toBool());
            QTest::qWait(300);
            auto *button = item(app.window->contentItem(), "downloadsServers");
            QVERIFY2(button->isVisible(), qPrintable(app.window->property("pending").toStringList().join(' ') + app.backend.get("downloads", "").toString()));
            press(button);
            QTRY_VERIFY(sheet->property("opened").toBool() && !jobs->property("visible").toBool());
            QTest::qWait(300);
            QVERIFY(sheet->property("visible").toBool());
            QTest::keyClick(app.window, Qt::Key_Escape);
            QTRY_VERIFY(!sheet->property("visible").toBool());
        }
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // A server that lets in one at a time still gives all, and a queue that was cut off goes on.
    void aNarrowServerGivesAll() {
        Web web;
        web.crowd = 1;
        QVariantList rows;
        for (const char *name : {"A", "B", "C", "D"}) {
            const QString path = QString("/%1.txt").arg(name);
            web.pages[path] = QByteArray(200000, name[0]);
            web.slow[path] = 700;
            rows << QVariantMap{{"name", path.mid(1)}, {"url", web.url + path}, {"folder", false}, {"size", 30000000}, {"time", 0}, {"exact", false}, {"link", false}};
        }
        for (auto &row : rows) { auto map = row.toMap(); map["size"] = 200000; row = map; }
        QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/Bookiro/Servers").removeRecursively();
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("lookOnline", false);
        auto *desk = app.window->findChild<QObject *>("serverDesk");
        app.backend.save("downloadsPaused", false);
        const QVariantMap server{{"id", "9"}, {"name", "One"}, {"url", web.url + "/"}, {"user", ""}, {"follow", QVariantList()}};
        desk->setProperty("servers", QVariantList{server});
        // As it was left the last time.
        app.backend.save("downloads", QString::fromUtf8(QJsonDocument(QJsonArray{QJsonObject{{"server", QJsonObject{{"id", "9"}}}, {"name", "Some"}, {"files", QJsonArray::fromVariantList(rows)}}}).toJson()));
        QMetaObject::invokeMethod(desk, "read");
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 4, 90000);
        QTRY_VERIFY(desk->property("idle").toBool());
        QCOMPARE(desk->property("broken").toInt(), 0);
        QCOMPARE(web.busiest, 1);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        desk->setProperty("servers", QVariantList());
        app.backend.save("servers", "[]");
    }

    // A server that wants a password gets it, and nobody else does.
    void aServerAsksForAPassword_data() { aServerIsBrowsed_data(); }
    void aServerAsksForAPassword() {
        QFETCH(QString, view);
        Web web;
        web.login = "Basic " + QByteArray("ole:hemmelig").toBase64();
        web.pages["/"] = "<a href='Sult.txt'>Sult.txt</a>";
        web.pages["/Sult.txt"] = "Det var i den tid";
        Stage app;
        QVERIFY(app.ready());
        auto *desk = app.window->findChild<QObject *>("serverDesk");
        desk->setProperty("servers", QVariantList());
        auto *shown = arranged(app, view);
        QVERIFY(shown);
        const auto within = [&](const char *name) { return item(shown->contentItem(), name); };
        const auto shoot = [&](const char *name) {
            if (const auto to = qEnvironmentVariable("BOOKIRO_SHOTS"); !to.isEmpty()) shown->grabWindow().save(to + "/" + view + "-" + name + ".png");
        };
        const auto type = [&](const QString &text) {
            for (const QChar c : text) QTest::keyClick(shown, c.toLatin1());
            QTest::keyClick(shown, Qt::Key_Return);
        };
        QMetaObject::invokeMethod(app.window, "browseServer", Q_ARG(QVariant, ""));
        QTRY_VERIFY(within("serverAddress") && within("serverAddress")->hasActiveFocus());
        type(web.url);
        // Nothing is lost on the way: the name is asked for, and then the word that was wrong.
        QTRY_VERIFY_WITH_TIMEOUT(within("serverUser")->hasActiveFocus(), 15000);
        QCOMPARE(within("serverRefused")->property("text").toString(), QString());
        type("ole");
        QTRY_VERIFY_WITH_TIMEOUT(within("serverSecret")->hasActiveFocus() && !within("serverRefused")->property("text").toString().isEmpty(), 15000);
        QTest::qWait(1500);
        shoot("wrong");
        type("hemmelig");
        QTRY_COMPARE_WITH_TIMEOUT(within("serverFolder")->property("count").toInt(), 1, 15000);
        QCOMPARE(within("serverSecret")->property("text").toString(), QString());
        const auto kept = app.backend.get("servers", "").toString();
        QVERIFY(kept.contains("ole"));
        QVERIFY(!kept.contains("hemmelig"));
        // It is still known for the next folder and the next book.
        within("serverFolder")->forceActiveFocus();
        QTest::keyClick(shown, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend.library().size(), 1, 15000);
        // What only the reader can decide is asked in words, and no is no.
        auto *hall = within("serverFolder");
        while (hall && !hall->property("question").isValid()) hall = hall->parentItem();
        QVERIFY(hall);
        QTRY_VERIFY(desk->property("idle").toBool());
        QTest::qWait(600);
        hall->setProperty("question", QVariantMap{{"ask", "key"}, {"detail", "bXSqhtCq06zGzu1Vh0EmhuWrmyiBWt7xc9dr865pvro="}, {"server", QVariantMap{{"url", web.url}}}});
        QTRY_VERIFY(within("serverTrust")->isVisible());
        QTest::qWait(200);
        shoot("key");
        QTest::keyClick(shown, Qt::Key_Escape);
        QTRY_VERIFY(!within("serverTrust")->isVisible());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
        desk->setProperty("servers", QVariantList());
        app.backend.save("servers", "[]");
    }

    // The time and size of an answer are limited as a whole, both while Bookiro runs and as it ends.
    // What is late, endless or cut short is no answer, even if the part that came makes sense.
    void thePanelTakesOnlyWholeAnswers_data() {
        QTest::addColumn<QString>("how");
        for (const auto *how : {"whole", "drips", "floods", "hangs"}) QTest::newRow(how) << how;
    }
    void thePanelTakesOnlyWholeAnswers() {
        QFETCH(QString, how);
        Stage app;
        QVERIFY(app.ready());
        auto *placer = app.window->findChild<Panel *>("placer");
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        placer->setProperty("places", QVariantMap());
        Hyprland desk;
        desk.panel = panel;
        placer->setProperty("socket", desk.fullServerName());
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        QTest::qWait(400);
        const auto before = placer->place();
        // Where it is now, told by one that answers from a thread of its own, as the app waits for it at the end.
        desk.at.translate(-100, 40);
        const auto answer = desk.answer("[[BATCH]]j/monitors");
        const auto path = app.dir.filePath("other");
        std::atomic<bool> stop = false;
        std::atomic<qint64> sent = 0;
        const int listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        qstrncpy(address.sun_path, path.toLocal8Bit(), sizeof address.sun_path);
        QVERIFY(!::bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof address) && !::listen(listener, 8));
        std::thread other([&] {
            while (!stop) {
                pollfd ready{listener, POLLIN, 0};
                if (::poll(&ready, 1, 20) < 1) continue;
                const int socket = ::accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
                pollfd asked{socket, POLLIN, 0};
                ::poll(&asked, 1, 200);
                char request[4096];
                (void)!::read(socket, request, sizeof request);
                const auto tell = [&](const QByteArray &text) {
                    const auto count = ::send(socket, text.constData(), text.size(), MSG_NOSIGNAL);
                    if (count > 0) sent += count;
                    return count > 0 || errno == EAGAIN;
                };
                tell(answer);
                const QByteArray more(how == "floods" ? 65536 : 1, ' ');
                // Three seconds stand for ever.
                for (QDeadlineTimer end(3000); how != "whole" && !stop && !end.hasExpired();) {
                    if (how != "hangs" && !tell(more)) break;
                    if (how == "hangs" && ::recv(socket, request, 1, 0) == 0) break;
                    QThread::msleep(how == "floods" ? 1 : 50);
                }
                ::close(socket);
            }
        });
        const auto end = qScopeGuard([&] { stop = true; other.join(); ::close(listener); });
        placer->setProperty("socket", path);

        // While it runs.
        placer->front(false);
        QTest::qWait(700);
        QCOMPARE(placer->place() != before, how == "whole");
        QVERIFY(sent < 6 * 1024 * 1024);

        // As it ends.
        placer->setProperty("places", QVariantMap());
        sent = 0;
        QElapsedTimer clock;
        clock.start();
        QEvent quit(QEvent::Quit);
        qApp->notify(qApp, &quit);
        QVERIFY2(clock.elapsed() < 1000, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(!panel->isVisible());
        QCOMPARE(placer->place() != before, how == "whole");
        QVERIFY(sent < 6 * 1024 * 1024);
    }

    // A titlebar has a button that closes the window. What is playing goes on.
    void closingThePanelHidesIt() {
        Stage app;
        QVERIFY(app.ready());
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        QVERIFY(!panel->close());
        QTRY_VERIFY(!panel->isVisible());
        QVERIFY(!app.window->isVisible());
        // The app asks a hidden one as well when it is to end, and gets no refusal.
        QVERIFY(panel->close());
    }

    void escapeClosesThePlayer_data() {
        QTest::addColumn<bool>("small");
        QTest::newRow("window") << false;
        QTest::newRow("panel") << true;
    }
    void escapeClosesThePlayer() {
        QFETCH(bool, small);
        Stage app;
        QVERIFY(app.ready());
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        if (small) {
            QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
            QTRY_VERIFY(panel->isVisible());
        }
        QQuickWindow *shown = small ? panel : app.window;
        auto *dialog = app.window->findChild<QObject *>("nowPlaying");
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::keyClick(shown, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        // Only the player. The next one is for the panel.
        QVERIFY(shown->isVisible());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // At the very edge the panel is resized, so the scroll bar keeps inside of that.
    void theBarScrollsBesideTheEdge() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Snow", 60)));
        auto *placer = app.window->findChild<Panel *>("placer");
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        placer->setProperty("places", QVariantMap());
        app.window->setProperty("bookMode", 0);
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        QTest::qWait(400);
        auto *bar = item(panel->contentItem(), "bookBar");
        QVERIFY(bar);
        auto *thumb = bar->property("contentItem").value<QQuickItem *>();
        const auto before = panel->size();
        const double from = bar->property("position").toDouble();
        const auto grab = thumb->mapToScene({thumb->width() / 2, thumb->height() / 2});
        QTest::mousePress(panel, Qt::LeftButton, {}, grab.toPoint());
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(panel, (grab + QPointF(-10, 200) * i / 8).toPoint());
        QTest::mouseRelease(panel, Qt::LeftButton, {}, (grab + QPointF(-10, 200)).toPoint());
        QCOMPARE(panel->size(), before);
        QTRY_VERIFY(bar->property("position").toDouble() > from + .1);
    }

    void thePanelKeepsThePageWhileItIsResized() {
        Stage app;
        QVERIFY(app.ready());
        QVERIFY(app.openNovel(app.novel("Snow", 120)));
        auto *placer = app.window->findChild<Panel *>("placer");
        auto *panel = app.window->findChild<QQuickWindow *>("pocket");
        placer->setProperty("places", QVariantMap());
        QTest::keyClick(app.window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(panel->isVisible());
        const auto words = [&] {
            auto *host = item(panel->contentItem(), "firstPage");
            for (auto *print : host ? items(host, "print") : QList<QQuickItem *>())
                if (print->isVisible()) {
                    QString text;
                    QMetaObject::invokeMethod(print, "getText", Q_RETURN_ARG(QString, text), Q_ARG(int, 0), Q_ARG(int, print->property("length").toInt()));
                    return text;
                }
            return QString();
        };
        QTRY_VERIFY(words().size() > 20);
        QTest::qWait(300);
        for (int i = 0; i < 4; ++i) {
            QTest::keyClick(panel, Qt::Key_Right);
            QTest::qWait(500);
        }
        const auto first = words().left(12);
        const auto size = words().size();
        const auto from = panel->size();
        const auto pull = [&](QSize to) {
            const auto start = panel->size();
            for (int i = 1; i <= 8; ++i) {
                panel->resize(start + (to - start) * i / 8);
                QTest::qWait(20);
            }
        };
        pull(from - QSize(120, 200));
        QTRY_VERIFY(words().size() < size);
        QTRY_VERIFY2(words().contains(first), qPrintable(first + " / " + words().left(60)));
        pull(from);
        QTRY_COMPARE(words().left(12), first);
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void aPlaceFitsTheScreenItComesBackTo() {
        const QRectF area(0, 0, 1440, 870);
        const auto saved = [](QRectF place, QSizeF area) {
            return QVariantMap{{"x", place.x()}, {"y", place.y()}, {"width", place.width()}, {"height", place.height()},
                               {"areaWidth", area.width()}, {"areaHeight", area.height()}};
        };
        QCOMPARE(Panel::recall(saved({100, 50, 500, 600}, area.size()), area), QRectF(100, 50, 500, 600));
        // By the right edge of a larger screen, or of one with another scale.
        QCOMPARE(Panel::recall(saved({2000, 700, 500, 600}, {2560, 1410}), area), QRectF(880, 160, 500, 600));
        QCOMPARE(Panel::recall(saved({0, 0, 2560, 1410}, {2560, 1410}), area), area);
        // Nothing saved, or nothing that makes sense.
        const auto usual = Panel::initial(area);
        QCOMPARE(usual, QRectF(946, 8, 484, 674));
        QCOMPARE(Panel::recall({}, area), usual);
        QCOMPARE(Panel::recall(saved({qQNaN(), 0, 400, 500}, area.size()), area), usual);
        QCOMPARE(Panel::recall(saved({10, 10, -4, 500}, area.size()), area), usual);
        QVERIFY(area.contains(Panel::recall(saved({1e9, -1e9, 1e9, 3}, area.size()), area)));
        // A screen smaller than the smallest panel.
        QCOMPARE(Panel::recall(saved({5, 5, 484, 674}, {800, 700}), {0, 0, 300, 400}), QRectF(0, 0, 300, 400));
    }

private slots:
    // Taking back "finished" on a book never opened left its place as an empty
    // text. The book then opened, but could not be left or remembered.
    void aBookIsWholeAfterFinishedIsTakenBack() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        app.window->resize(1300, 800);
        const auto text = app.novel("Novel", 60);
        QVERIFY(fetch(app, worker, {media(text, 0, {{"title", "Novel"}})}));
        QString words;
        for (int i = 0; i < 400; ++i) words += QString("Sentence %1 is about the snow in the valley. ").arg(i);
        write(worker.dir.filePath("read.json"), QJsonDocument(QJsonObject{{"chunks", QJsonArray{words, words}}, {"count", 2}, {"images", QJsonArray()}, {"files", QJsonArray{0, 1}}, {"hrefs", QJsonArray{"a", "b"}}, {"toc", QJsonArray()}}).toJson(QJsonDocument::Compact));
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        auto *shelf = app.find("shelf");
        QTRY_COMPARE(shelf->property("count").toInt(), 1);
        QQuickItem *cover = nullptr;
        QMetaObject::invokeMethod(shelf, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, cover), Q_ARG(int, 0));
        QVERIFY(cover);
        QTest::qWait(150);
        QTest::mouseClick(app.window, Qt::RightButton, {}, cover->mapToScene({60, 60}).toPoint());
        QObject *menu = nullptr;
        QTRY_VERIFY((menu = app.window->findChild<QObject *>("itemMenu")) && menu->property("opened").toBool());
        press(entry(menu, "Mark as finished"));
        QTRY_VERIFY(app.find("undo")->isVisible());
        QTRY_VERIFY(!menu->property("visible").toBool());
        press(app.find("undo"));
        QTRY_COMPARE(app.backend.get("progress" + text, "").toString(), QString());
        press(cover);
        QTRY_VERIFY(app.window->property("doc").toMap().contains("count"));
        QTest::qWait(700);
        for (int i = 0; i < 3; ++i) { QTest::keyClick(app.window, Qt::Key_PageDown); QTest::qWait(700); }
        // Out by the button, and in again at the same place.
        for (auto *each : app.window->findChildren<QQuickItem *>())
            if (each->isVisible() && each->property("tip").toString().startsWith("Library")) { press(each); break; }
        QTRY_VERIFY(app.window->property("book").toMap().isEmpty());
        QVERIFY(app.backend.get("anchor" + text, -1).toInt() > 0);
        QVERIFY(app.backend.get("pos" + text, "").toString().contains("locator"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

private:
    // One thing on the screen that answers to a person.
    struct Control {
        QPointer<QQuickItem> item;
        QString kind, name;
        QString key() const { return kind + ' ' + name; }
        QPointF middle() const { return item->mapToScene({item->width() / 2, item->height() / 2}); }
    };
    static bool listens(const QQuickItem *it) {
        // A text takes presses only for its links, and the window's own item for none.
        if (it->inherits("QQuickText") || !it->parentItem()) return false;
        // A plain item passes them on, also when a handler in it looks for touch.
        if (it->acceptedMouseButtons() & Qt::LeftButton && it->metaObject() != &QQuickItem::staticMetaObject) return true;
        for (const auto *child : it->children())
            if (child->inherits("QQuickTapHandler") && child->property("enabled").toBool() && child->property("acceptedButtons").toInt() & Qt::LeftButton) return true;
        return false;
    }
    static QString kindOf(const QQuickItem *it) {
        static const QList<std::pair<const char *, const char *>> kinds{{"QQuickMenuItem", "line"}, {"QQuickCheckBox", "check"}, {"QQuickItemDelegate", "row"}, {"QQuickAbstractButton", "button"}, {"QQuickSlider", "slider"},
            {"QQuickComboBox", "list"}, {"QQuickTextField", "field"}, {"QQuickTextEdit", "text"}, {"QQuickScrollBar", "scroll bar"}, {"QQuickFlickable", "flick"}, {"QQuickMouseArea", "area"}};
        for (const auto &[type, name] : kinds)
            if (it->inherits(type)) return QString::fromLatin1(name);
        return listens(it) ? "tap" : QString();
    }
    static QString nameOf(QQuickItem *it) {
        QString name;
        if (const auto *access = QAccessible::queryAccessibleInterface(it)) name = access->text(QAccessible::Name);
        // The style gives a button its text as a name when a screen reader asks.
        if (name.isEmpty()) name = it->property(it->inherits("QQuickAbstractButton") ? "text" : "placeholderText").toString();
        for (auto *up = it; name.isEmpty() && up; up = up->parentItem()) name = up->objectName().isEmpty() ? QString() : (up == it ? "" : "in ") + up->objectName();
        return name;
    }
    static void walk(QQuickItem *from, QList<Control> &found) {
        if (!from->isVisible() || from->opacity() == 0) return;
        const QString kind = kindOf(from);
        // A flickable's wheel and drag, and the parts of a field or a list, are its own.
        if (!kind.isEmpty() && kind != "flick" && from->isEnabled() && from->width() >= 1 && from->height() >= 1) found << Control{from, kind, nameOf(from)};
        for (auto *child : from->childItems()) walk(child, found);
    }
    static QList<QQuickItem *> stacked(const QQuickItem *of) {
        auto children = of->childItems();
        std::stable_sort(children.begin(), children.end(), [](auto *a, auto *b) { return a->z() < b->z(); });
        return children;
    }
    // Who gets a press here: the first that listens, or hides what is under it.
    static QQuickItem *topmost(QQuickItem *from, QPointF scene) {
        if (!from->isVisible() || !from->isEnabled() || from->opacity() == 0) return nullptr;
        const bool inside = !from->inherits("QQuickOverlay") && from->contains(from->mapFromScene(scene)); // that one lets through what no sheet stops
        if (from->clip() && !inside) return nullptr;
        const auto children = stacked(from);
        for (int i = children.size() - 1; i >= 0; --i)
            if (children[i]->z() >= 0)
                if (auto *hit = topmost(children[i], scene)) return hit;
        if (inside && (listens(from) || (from->inherits("QQuickRectangle") && from->property("color").value<QColor>().alpha() == 255))) return from;
        for (int i = children.size() - 1; i >= 0; --i)
            if (children[i]->z() < 0)
                if (auto *hit = topmost(children[i], scene)) return hit;
        return nullptr;
    }
    static QQuickWindow *shownIn(Stage &app) {
        auto *pocket = app.window->findChild<QQuickWindow *>("pocket");
        return app.window->property("compact").toBool() ? pocket : app.window;
    }
    // The sheet or menu on top, or the window itself.
    static QQuickItem *front(QQuickWindow *window) {
        for (auto *child : window->contentItem()->childItems())
            if (child->inherits("QQuickOverlay")) {
                const auto popups = stacked(child);
                for (int i = popups.size() - 1; i >= 0; --i)
                    if (popups[i]->isVisible() && popups[i]->inherits("QQuickPopupItem") && !(popups[i]->parent() && popups[i]->parent()->inherits("QQuickToolTip"))) return popups[i];
            }
        return window->contentItem();
    }
    static bool asking(Stage &app) {
        auto *top = front(shownIn(app))->parent();
        return top && top->inherits("QQuickMenu");
    }
    static QList<Control> controls(Stage &app) {
        QList<Control> found;
        walk(front(shownIn(app)), found);
        return found;
    }
    // Brings it into sight, as a person scrolls to it.
    static void reveal(QQuickItem *it) {
        for (auto *up = it->parentItem(); up; up = up->parentItem())
            if (up->inherits("QQuickFlickable")) {
                const double top = it->mapToItem(up, QPointF(0, 0)).y(), y = up->property("contentY").toDouble();
                const double least = up->property("originY").toDouble(), most = least + qMax(0.0, up->property("contentHeight").toDouble() - up->height());
                if (top < 0 || top + it->height() > up->height()) up->setProperty("contentY", qBound(least, y + top - (up->height() - it->height()) / 2, most));
                const double left = it->mapToItem(up, QPointF(0, 0)).x();
                if (left < 0 || left + it->width() > up->width()) up->setProperty("contentX", qMax(0.0, up->property("contentX").toDouble() + left));
            }
    }
    static void run(Stage &app, const char *name) { QMetaObject::invokeMethod(app.window, name); }
    template <typename... Args> static void run(Stage &app, const char *name, Args... args) { QMetaObject::invokeMethod(app.window, name, Q_ARG(QVariant, QVariant(args))...); }

private slots:
    // Tab goes to every button, and then Enter, the keypad's too, has to choose
    // it as the space bar does.
    void enterChoosesWhatHasTheKeyboard() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("muteForTest", true);
        shelf(app, worker);
        const auto choose = [&](const QString &view, const QString &place, const QString &name, int key) {
            if (!go(app, worker, view, place)) return false;
            QQuickItem *it = nullptr;
            for (const auto &each : controls(app)) if (!it && each.name == name) it = each.item;
            for (int i = 0; it && i < 60 && !it->hasActiveFocus(); ++i) QTest::keyClick(it->window(), Qt::Key_Tab);
            if (!it || !it->hasActiveFocus()) { qWarning() << "no way to" << view << place << name; return false; }
            QTest::keyClick(it->window(), Qt::Key(key));
            return true;
        };
        const auto shut = [&] { return front(shownIn(app)) == shownIn(app)->contentItem(); };
        // The sweep takes both keys and every view.
        const bool whole = qEnvironmentVariableIsSet("BOOKIRO_SWEEP");
        for (const int key : {int(Qt::Key_Return), int(Qt::Key_Enter)}) {
            if (!whole && key == Qt::Key_Enter) break;
            for (const char *view : {"compact", "480"}) {
                if (!whole && view == QString("480")) break;
                QVERIFY(choose(view, "home", "Settings", key));
                QTRY_COMPARE(app.window->property("route").toInt(), 4);
            }
            for (const char *view : {"1300", "480"}) {
                if (!whole && view == QString("480")) break;
                QVERIFY(choose(view, "bar", "Play or pause", key));
                QTRY_VERIFY(sounding(app));
                QVERIFY(choose(view, "bar", "Now playing", key));
                QTRY_VERIFY(app.window->findChild<QObject *>("nowPlaying")->property("opened").toBool());
                if (!whole) continue;
                QVERIFY(choose(view, "playing", "Play or pause", key));
                QTRY_VERIFY(sounding(app));
                QVERIFY(choose(view, "playing", "Close", key));
                QTRY_VERIFY(shut());
            }
            for (const char *place : {"consent", "restore", "details", "link 0"}) {
                if (!whole && place != QString("consent")) break;
                QVERIFY(choose("1300", place, "Cancel", key));
                QTRY_VERIFY2(shut(), place);
            }
            for (const char *name : {"Sort by", "Add"}) {
                QVERIFY(choose("1300", "books grid", name, key));
                QTRY_VERIFY(!shut());
            }
        }
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

private:
    // What a person can see right now.
    static void words(QQuickItem *from, QStringList &found) {
        if (!from->isVisible() || from->opacity() == 0) return;
        if (from->inherits("QQuickText") || from->inherits("QQuickTextInput")) {
            const QString text = from->property("text").toString();
            if (!text.isEmpty()) found << text;
        }
        for (auto *child : from->childItems()) words(child, found);
    }
    // The system's own choosers are not in the window; being asked for is all there is to see.
    static bool chooser(const QObject *it) {
        const QString type = it->metaObject()->className();
        return (type.contains("FileDialog") || type.contains("FolderDialog")) && it->metaObject()->indexOfMethod("close()") >= 0;
    }
    static QList<QObject *> choosers(Stage &app) {
        QList<QObject *> found;
        for (auto *each : app.window->findChildren<QObject *>()) if (chooser(each) && each->property("visible").toBool()) found << each;
        return found;
    }

private:
    static const QStringList &places() {
        static const QStringList all{"home", "books grid", "books list", "audio grid", "audio list", "podcasts", "search", "nothing found", "all done", "settings", "transfers", "note", "bar", "playing", "playing marks",
            "read scroll", "read book", "read comic", "contents", "bookmarks", "type", "type comic", "full page",
            "help", "link 0", "link 1", "link 2", "choices", "server form", "servers", "server folder", "finder", "consent", "no downloads", "queue", "jobs", "jobs paused", "restore", "details", "lookup",
            "menu book", "menu episode", "menu add", "menu speed", "menu sleep", "sort",
            "welcome 0", "welcome 1", "welcome 2", "welcome 3", "welcome 4", "welcome 5"};
        return all;
    }
    // Two books, a comic, a long talk with chapters in two files, and two episodes.
    static void shelf(Stage &app, FakeWorker &worker) {
        QVariantList rows;
        const auto text = app.novel("Novel", 60);
        rows << media(text, 0, {{"title", "Novel"}, {"source", QUrl::fromLocalFile(text).toString()}}) << media("/x/other.txt", 0, {{"title", "Other"}});
        rows << media("/x/comic.cbz", 0, {{"title", "Comic"}, {"ext", "CBZ"}});
        for (const char *name : {"talk/1.wav", "talk/2.wav"}) {
            const QString path = app.dir.filePath(name);
            QDir().mkpath(QFileInfo(path).path());
            writeTone(path, {{60, 0.3}});
            rows << media(path, 1, {{"title", name}, {"source", QUrl::fromLocalFile(path).toString()}});
        }
        for (const char *name : {"e1", "e2"})
            rows << media(name, 2, {{"title", name}, {"feed", "https://f"}, {"author", "Show"}, {"source", QUrl::fromLocalFile(app.dir.filePath("talk/1.wav")).toString()}});
        for (const char *name : {"g1", "g2"})
            rows << media(name, 2, {{"title", name}, {"feed", "https://g"}, {"author", "Chat"}, {"source", QUrl::fromLocalFile(app.dir.filePath("talk/2.wav")).toString()}});
        fetch(app, worker, rows, "acquire");
        QString words;
        for (int i = 0; i < 400; ++i) words += QString("Sentence %1 is about the snow in the valley. ").arg(i);
        QJsonObject doc{{"chunks", QJsonArray{"<h2>One</h2>" + words, "<h2>Two</h2>" + words}}, {"count", 2}, {"images", QJsonArray()}, {"files", QJsonArray{0, 1}}, {"hrefs", QJsonArray{"a", "b"}},
                        {"toc", QJsonArray{QJsonObject{{"title", "One"}, {"href", "a"}, {"level", 0}}, QJsonObject{{"title", "Two"}, {"href", "b"}, {"level", 0}}}}};
        write(worker.dir.filePath("read.json"), QJsonDocument(doc).toJson(QJsonDocument::Compact));
        write(worker.dir.filePath("chapters.json"), "{\"chapters\":[{\"name\":\"First\",\"ms\":0},{\"name\":\"Second\",\"ms\":20000},{\"name\":\"Third\",\"ms\":40000}]}");
    }
    static bool near(Stage &app, double ms) { return qAbs(app.window->property("mediaPosition").toDouble() - ms) < 900; }
    static double placeIn(Stage &app) {
        auto *where = item(shownIn(app)->contentItem(), "where");
        return where ? where->property("value").toDouble() / where->property("to").toDouble() : -1;
    }
    static QString titleOf(Stage &app, const char *name) { return app.window->property(name).toMap()["title"].toString(); }
    // A quarter into the book, by the slider, so that both ways lead somewhere.
    static bool aside(Stage &app) {
        auto *where = item(shownIn(app)->contentItem(), "where");
        if (!where || !where->isVisible()) return false;
        QTest::mouseClick(where->window(), Qt::LeftButton, {}, where->mapToScene({where->width() / 4, where->height() / 2}).toPoint());
        return QTest::qWaitFor([&] { return placeIn(app) > 0.1; }) && (QTest::qWait(400), true);
    }
    static inline int settle = 260; // what moves needs time to come to rest
    static bool shut(Stage &app) {
        for (auto *popup : app.window->findChildren<QObject *>())
            if (popup->inherits("QQuickPopup") && popup->property("visible").toBool()) QMetaObject::invokeMethod(popup, "close");
        return QTest::qWaitFor([&] { return front(shownIn(app)) == shownIn(app)->contentItem(); }, 3000);
    }
    static QObject *titled(Stage &app, const QString &title) {
        for (auto *popup : app.window->findChildren<QObject *>())
            if (popup->inherits("QQuickDialog") && popup->property("title").toString() == title) return popup;
        return nullptr;
    }
    static bool go(Stage &app, FakeWorker &worker, const QString &view, const QString &place) {
        auto *w = app.window;
        if (!shut(app)) return false;
        if (w->visibility() == QWindow::FullScreen) w->showNormal();
        if (app.backend.library().size() != 9) run(app, "takeBack");
        const bool compact = view == "compact";
        if (w->property("book").toMap().size()) { w->setProperty("bookMode", 0); run(app, "leave"); }
        if (!w->property("transfer").toString().isEmpty()) {
            app.backend.stopTransfer();
            if (!QTest::qWaitFor([&] { return w->property("transfer").toString().isEmpty(); }, 3000)) w->setProperty("transfer", "");
        }
        if (w->property("track").toMap().size()) run(app, "closePlayer");
        if (w->property("compact").toBool() != compact || !shownIn(app)->isVisible()) run(app, "present", compact);
        if (!compact) w->resize(view.toInt(), 800);
        auto *window = shownIn(app);
        window->requestActivate();
        if (!QTest::qWaitForWindowActive(window)) return false;
        for (const auto &[name, value] : std::initializer_list<std::pair<const char *, QVariant>>{{"hideDone", false}, {"grid", true}, {"onlyFeed", ""}, {"readingOnly", false}, {"panel", false}, {"panelTab", 0}, {"pace", 1}, {"jump", 15},
             {"pending", QVariantList()}, {"transfer", ""}, {"order", 0}, {"typeSize", 22}, {"leading", 1.45}, {"typeface", 0}, {"paper", 0}, {"zoom", 1}, {"syncFolder", ""}, {"syncStarted", 0}, {"activity", QVariantList()}, {"desktopColors", false}, {"bookMode", 0}, {"lively", settle > 100}, {"lookOnline", false}, {"message", ""}})
            w->setProperty(name, value);
        auto *search = item(window->contentItem(), "search");
        search->setProperty("text", "");
        auto *queue = w->findChild<QObject *>("serverDesk");
        QMetaObject::invokeMethod(queue, "stop");
        QMetaObject::invokeMethod(queue, "clear");
        queue->setProperty("paused", false);
        const auto rows = app.backend.library();
        const auto row = [&](const QString &title) { for (const auto &each : rows) if (each.toMap()["key"].toString().endsWith(title, Qt::CaseInsensitive) || each.toMap()["title"] == title) return each; return QVariant(); };
        app.backend.rename(row("novel.txt").toMap()["key"].toString(), "Novel", "Someone");
        for (const auto &each : rows) for (const auto &[what, value] : std::initializer_list<std::pair<const char *, QVariant>>{{"progress", ""}, {"marks", "[]"}, {"cue", "[]"}, {"audio", 0}, {"page", 0}, {"offset", 0}, {"anchor", -1}, {"offline", each.toMap()["source"]}}) app.backend.save(what + each.toMap()["key"].toString(), value);
        run(app, "visit", 3);
        const auto dialog = [&](const QString &title) { auto *it = titled(app, title); return it && QMetaObject::invokeMethod(it, "open") && QTest::qWaitFor([&] { return it->property("opened").toBool(); }); };
        const auto settled = [&] { QTest::qWait(settle); return true; };
        const auto play = [&] {
            run(app, "openItem", row("talk/1.wav"));
            if (!QTest::qWaitFor([&] { return w->property("mediaPosition").toDouble() > 0 && w->property("chapters").toList().size() == 3; }, 5000)) return false;
            run(app, "playPause");
            // In the middle, so that there is something to go back to.
            run(app, "seekTo", 25000);
            return shut(app) && QTest::qWaitFor([&] { return near(app, 25000); });
        };
        const auto read = [&](const QString &title, int mode) {
            w->setProperty("bookMode", mode);
            w->setProperty("doc", QVariantMap());
            run(app, "openFrom", row(title), false);
            return QTest::qWaitFor([&] { return w->property("doc").toMap().contains("count"); }, 5000) && settled() && aside(app);
        };
        if (place == "home" || place == "settings") { if (place == "settings") { w->setProperty("syncFolder", "/x/shared"); run(app, "visit", 4); } return settled(); }
        if (place.startsWith("books") || place.startsWith("audio")) { run(app, "visit", place.startsWith("books") ? 0 : 1); w->setProperty("grid", place.endsWith("grid")); return settled(); }
        if (place == "podcasts") { run(app, "visit", 2); return settled(); }
        if (place == "search") { run(app, "visit", 0); search->setProperty("text", "e"); return settled(); }
        if (place == "nothing found") { run(app, "visit", 0); search->setProperty("text", "qqq"); return settled(); }
        if (place == "all done") { run(app, "visit", 1); for (const char *t : {"talk/1.wav", "talk/2.wav"}) run(app, "setFinished", row(t), true); w->setProperty("hideDone", true); w->setProperty("message", ""); return settled(); }
        if (place == "transfers" || place.startsWith("jobs")) {
            w->setProperty("pending", QVariantList{"magnet:?xt=urn:btih:0123456789"});
            w->setProperty("activity", QVariantList{row("Novel").toMap()["key"]});
            if (place == "jobs") run(app, "runNext");
            return place == "transfers" ? settled() : (run(app, "showDownloads"), settled());
        }
        if (place == "note") { w->setProperty("activity", QVariantList{row("talk/2.wav").toMap()["key"]}); run(app, "setFinished", row("Novel"), true); return settled(); }
        if (place == "bar") return play() && settled();
        if (place.startsWith("playing")) {
            if (!play()) return false;
            if (place.endsWith("marks")) w->setProperty("audioMarks", QVariantList{5000, 30000});
            run(app, "bed", 15);
            return QMetaObject::invokeMethod(w->findChild<QObject *>("nowPlaying"), "open") && settled();
        }
        if (place.contains("comic")) {
            const QString plain = worker.dir.filePath("read.json"), kept = worker.dir.filePath("kept.json");
            QFile::rename(plain, kept);
            QImage picture(600, 900, QImage::Format_RGB32);
            picture.fill(Qt::darkCyan);
            picture.save(app.dir.filePath("page.png"));
            write(plain, "{\"count\":5,\"image\":\"" + QUrl::fromLocalFile(app.dir.filePath("page.png")).toEncoded() + "\"}");
            const bool came = read("Comic", 1);
            QFile::remove(plain);
            QFile::rename(kept, plain);
            w->setProperty("zoom", place.startsWith("type") ? 1.25 : 1); // larger, the next page is the rest of this one first
            if (place.startsWith("type")) QMetaObject::invokeMethod(w->findChild<QObject *>("typeMenu"), "open");
            return came && settled();
        }
        if (place.startsWith("read") || QStringList{"contents", "bookmarks", "type", "full page", "finder"}.contains(place)) {
            if (!read("Novel", place == "read scroll" ? 0 : 1)) return false;
            if (place == "bookmarks") {
                run(app, "markPage");
                auto *where = item(shownIn(app)->contentItem(), "where");
                // And on, so that the bookmark is a way back.
                QTest::mouseClick(where->window(), Qt::LeftButton, {}, where->mapToScene({where->width() * 0.75, where->height() / 2}).toPoint());
                QTest::qWait(500);
            }
            if (place == "contents" || place == "bookmarks") run(app, "openPanel", place == "bookmarks" ? 1 : 0);
            if (place == "bookmarks") w->setProperty("message", "");
            if (place == "full page") run(app, "chrome");
            if (place == "type") QMetaObject::invokeMethod(w->findChild<QObject *>("typeMenu"), "open");
            if (place == "finder") QMetaObject::invokeMethod(w->findChild<QObject *>("finder"), "open");
            return settled();
        }
        if (place == "help") return dialog("Keyboard shortcuts") && settled();
        if (place.startsWith("link")) {
            run(app, "askFor", place.right(1).toInt());
            return settled();
        }
        if (place.startsWith("server")) {
            const QVariantMap nas{{"id", "1"}, {"name", "NAS"}, {"url", "ftp://nas/"}, {"user", "ole"}, {"mode", "tls"}, {"follow", QVariantList{"ftp://nas/new/"}}};
            w->findChild<QObject *>("serverDesk")->setProperty("servers", place == "server form" ? QVariantList() : QVariantList{nas});
            run(app, "browseServer", "");
            if (!QTest::qWaitFor([&] { return item(window->contentItem(), "serverFolder"); }, 4000)) return false;
            QObject *hall = item(window->contentItem(), "serverFolder");
            while (hall && !hall->property("question").isValid()) hall = static_cast<QQuickItem *>(hall)->parentItem();
            if (!hall) return false;
            // The last place may have left a menu open.
            hall->setProperty("picked", QVariantMap());
            hall->setProperty("busy", false);
            hall->setProperty("searching", false);
            hall->setProperty("server", nas);
            hall->setProperty("url", "ftp://nas/books/");
            hall->setProperty("entries", QVariantList{QVariantMap{{"name", "Sound"}, {"url", "ftp://nas/books/Sound/"}, {"folder", true}, {"size", -1}, {"time", 0}},
                                                      QVariantMap{{"name", "Book.epub"}, {"url", "ftp://nas/books/Book.epub"}, {"folder", false}, {"size", 5000}, {"time", 1798700000000.0}, {"state", "new"}}});
            hall->setProperty("view", place == "servers" ? "servers" : place == "server form" ? "form" : "folder");
            return settled();
        }
        if (place == "choices") {
            write(worker.dir.filePath("discover.json"), "{\"choices\":[{\"title\":\"Pod A\",\"link\":\"https://a\"},{\"title\":\"Pod B\",\"link\":\"https://b\"}]}");
            app.backend.run("discover", "x", 0);
            return QTest::qWaitFor([&] { return front(window) != window->contentItem(); }, 4000) && settled();
        }
        if (place == "consent") { titled(app, "Start BitTorrent?")->setProperty("src", "magnet:?xt=urn:btih:0123456789"); return dialog("Start BitTorrent?") && settled(); }
        if (place == "queue") {
            auto *desk = w->findChild<QObject *>("serverDesk");
            desk->setProperty("paused", true);
            const QVariantMap nas{{"id", "1"}, {"name", "NAS"}, {"url", "ftp://nas/"}, {"user", "ole"}, {"follow", QVariantList()}};
            QVariantList rows;
            for (const char *name : {"One.epub", "Two.epub"}) rows << QVariantMap{{"name", name}, {"url", QString("ftp://nas/") + name}, {"folder", false}, {"size", 5000}, {"time", 0}};
            QMetaObject::invokeMethod(desk, "grab", Q_ARG(QVariant, nas), Q_ARG(QVariant, rows), Q_ARG(QVariant, ""));
            run(app, "showDownloads");
            return settled();
        }
        if (place == "no downloads") { run(app, "showDownloads"); return settled(); }
        if (place == "restore") { titled(app, "Import Bookiro backup?")->setProperty("sourcePath", "/x/backup.zip"); return dialog("Import Bookiro backup?") && settled(); }
        if (place == "details") { run(app, "editDetails", row("Novel")); return settled(); }
        if (place == "lookup") {
            write(worker.dir.filePath("lookup.json"), "{\"answers\":[{\"title\":\"Found\",\"author\":\"Her\",\"year\":\"1999\",\"origin\":\"X\",\"thumb\":\"\",\"pictures\":[\"https://example.org/a.jpg\"]}],\"asked\":{\"title\":\"Novel\",\"author\":\"\"}}");
            run(app, "lookUp", row("Novel"));
            return QTest::qWaitFor([&] { return w->findChild<QObject *>("lookup")->property("answers").toList().size() == 1; }, 4000) && settled();
        }
        if (place == "menu book" || place == "menu episode") {
            QMetaObject::invokeMethod(w, "ask", Q_ARG(QVariant, row(place == "menu book" ? "Novel" : "e1")), Q_ARG(QVariant, QVariant::fromValue(window->contentItem())), Q_ARG(QVariant, 60), Q_ARG(QVariant, 80));
            return settled();
        }
        if (place == "menu speed" || place == "menu sleep") {
            if (!play()) return false;
            settled();
            for (auto *each : items(window->contentItem(), place == "menu speed" ? "speed" : "sleep")) if (each->isVisible()) { press(each); return settled(); }
            return false;
        }
        if (place == "menu add") {
            auto *add = item(window->contentItem(), "add");
            if (!add || !add->isVisible()) return false; // a narrow window has tiles for these
            press(add);
            return settled();
        }
        if (place == "sort") {
            run(app, "visit", 0);
            settled();
            press(item(window->contentItem(), "sorter"));
            return settled();
        }
        if (place.startsWith("welcome")) {
            auto *welcome = w->findChild<QObject *>("welcome");
            QMetaObject::invokeMethod(welcome, "open");
            auto *sheet = welcome->property("item").value<QObject *>();
            if (!sheet) return false;
            sheet->setProperty("still", true);
            settled();
            sheet->setProperty("index", place.right(1).toInt());
            return settled() && settled();
        }
        return false;
    }

    // What every control is for. The first line that fits the place and the
    // control counts, and a control that no line fits fails the test, so a new
    // button is not left out. The effect is what a person sees come of it:
    //   route N        the page N of the window is shown
    //   book T         the book T is open
    //   plays T        T is heard, and is what the player holds
    //   silent         the sound has stopped
    //   at MS          the player has moved there
    //   sees T         the words T have come into sight, and "gone T" the opposite
    //   sheet T        the sheet or menu with the words T is on top, "shut" none is
    //   file           a file or folder chooser is asked for
    //   asks OP        the worker got the job OP
    //   P=V            the window's property P has become V
    //   focus          it has the keyboard, to be typed in or walked through
    //   marks N        the book has N bookmarks, and "marked" at least one
    //   on, back       further on, or back, in the book, and "half" the middle of it
    //   changes        the picture has changed, where that is all there is to see
    // All of them, joined by " & ", have to be false before the press and true
    // after it. "-" is a control that is not pressed, for the reason given.
    // The last word is why it may be under 44 pixels, or covered.
    struct Purpose { const char *place, *control, *effect, *why; };
    static const QList<Purpose> &purposes() {
        static const QList<Purpose> all{
            // Servers
            {"server form", "tap in Sheet.*", "-", "what lies behind the fields"},
            {"server folder", "tap in serverFolder", "-", "the mark of a check box, which is pressed as a whole"},
            {"server.*", "tap Menu", "-", "the menu itself"},
            {"server.*", "button Close", "shut", ""},
            {"server.*", "button Refresh", "asks browse", ""},
            {"server folder", "button (Back|NAS)", "asks browse", ""},
            {"server form", "button Connect", "-", "there is no address yet"},
            {"server form", "check .*", "changes", ""},
            {"servers", "(row|button) NAS.*", "asks browse", ""},
            {"servers", "button More", "sees Remove this server", ""},
            {"servers", "button Add a server", "sees Connect", ""},
            {"servers", "button Look for new books now", "asks follow", ""},
            {"server folder", "button Change the order", "changes", ""},
            {"server folder", "(row|button) Sound.*", "asks browse", ""},
            {"server folder", "(row|button) Book.epub.*", "asks grab", ""},
            {"server folder", "button Get all in this folder", "asks survey", ""},
            {"server folder", "button Get.*", "asks grab", ""},
            {"server folder", "button New books here come by themselves", "asks survey", ""},
            {"server folder", "check Select .*", "sees Get 1 selected", ""},
            {".*", "tap (in (ApplicationWindow|stage)|Dialog|Sheet.*|Choices.*|Welcome|(QQuick)?Popup)", "-", "the ground of a window, sheet or menu, which only keeps presses from what is under it"},
            {".*", "area ((head|book|player|side|top)Handle|edge.*)", "-", "moves or resizes the panel; thePanelGoesWhereItIsPut drags them"},
            {".*", "button More", "sees Mark as finished|sees Mark as not finished", ""},
            {".*", "scroll bar.*", "-", "16 px beside what also scrolls by wheel, finger and keys"},
            // What a place has by the time it is shown, or shows in its own way
            {"contents", "button Contents  ·.*", "panel=false", ""},
            {"bookmarks", "button Contents  ·.*", "panel=false", ""},
            {"bookmarks", "button Bookmark or highlight.*", "marks 2", ""},
            {"read book|contents", "area in body", "-", "the ribbon of a bookmark that is there"},
            {"bookmarks", "area in body", "marks 0", "40 px; the button in the bar does the same"},
            {"read .*", "tap in viewport", "readingOnly=true", ""},
            {"full page", "tap in viewport", "readingOnly=false", ""},
            {"contents", "row in side#0", "back", ""},
            {"contents", "row in side#1", "on", ""},
            {"bookmarks", "row in side", "back", ""},
            {"playing.*", "list Chapters", "sheet First", ""},
            {"link 0", "button Link", "-", "what is chosen"}, {"link 1", "button Podcast", "-", "what is chosen"}, {"link 2", "button Book catalog", "-", "what is chosen"},
            {"link.*", "button Link", "sheet Add a link", ""},
            {"link.*", "button Podcast", "sheet Find a podcast", ""},
            {"link.*", "button Book catalog", "sheet Open a book catalog", ""},
            // Downloads
            {"queue", "button Resume the downloads", "asks grab", ""},
            {"queue", "button Get this first", "changes", ""},
            {"queue", "button Cancel", "changes", ""},
            {"queue", "(row|button) (One|Two)\\.epub.*", "-", "goes first in line, which it may be"},
            {"queue|jobs.*|no downloads", "button Close", "shut", ""},
            {"queue|jobs.*|no downloads", "tap in Downloads.*", "-", "what lies behind the list"},
            {"no downloads", "button Browse a server", "gone Browse a server", ""},
            {"welcome 1", "button Mark", "-", "the page that is shown"},
            {"welcome 0", "button Read", "-", "the page that is shown"},
            {"welcome 1", "button Page color 1", "changes", ""},
            {"welcome 1", "button Page color 2", "-", "what is chosen"},
            {"welcome 2", "button Listen", "-", "the page that is shown"},
            {"welcome 3", "button Compact", "-", "the page that is shown"},
            {"welcome 4", "button Sync", "-", "the page that is shown"},
            {"welcome 5", "button Start", "-", "the page that is shown"},
            {"welcome.*", "button Compact", "step 3", ""},
            {"welcome 3", "button Compact reader.*", "changes", ""},
            {"welcome 4", "slider .*", "changes", "32 px in a picture of the reader"},
            // The way about
            {"home|note|bar|transfers", "(button|area) Home", "-", "the page that is shown"},
            {".*", "area Home", "route=3", ""},
            {"settings", "button Settings", "-", "the page that is shown"},
            {"books.*|search|nothing found", "button Books", "-", "the page that is shown"},
            {"audio.*|all done", "button Audiobooks", "-", "the page that is shown"},
            {"podcasts", "button Podcasts", "-", "the page that is shown"},
            {".*", "button Home", "route=3", ""},
            {".*", "button Books", "route=0", ""},
            {".*", "button Audiobooks", "route=1", ""},
            {".*", "button Podcasts", "route=2", ""},
            {".*", "button Settings", "route=4", ""},
            {".*", "button Add", "sheet A feed, a magnet or a book on the web", ""},
            {".*", "button Compact( reader.*)?", "compact=true", ""},
            {".*", "button Expand.*", "compact=false", ""},
            {"playing.*", "button Close", "shut", ""},
            {".*", "button Close", "hidden", ""},
            // Home
            {".*", "button Show all 3", "route=0", ""},
            {".*", "button Show all 2", "route=1", ""},
            {".*", "button Show all 4", "route=2", ""},
            {".*", "button Novel, Someone.*", "book Novel", ""},
            {".*", "button Other, Someone.*", "book Other", ""},
            {".*", "button Comic, Someone.*", "book Comic", ""},
            {".*", "button talk/1.wav, Someone.*", "plays talk/1.wav", ""},
            {".*", "button talk/2.wav, Someone.*", "plays talk/2.wav", ""},
            {".*", "button e1, .*", "plays e1", ""},
            {".*", "button e2, .*", "plays e2", ""},
            {".*", "button g1, .*", "plays g1", ""},
            {".*", "button g2, .*", "plays g2", ""},
            {"transfers", "area in (ApplicationWindow|stage)|button Read on", "book Novel", ""},
            {".*", "area in (ApplicationWindow|stage)|button Listen on", "plays *", ""},
            {".*", "button Read on", "book *", ""},
            {"server folder", "line Change address or password", "sees Connect", ""},
            {"server folder", "line (Stop following its folders|Remove this server)", "-", "the menu closes over what it did"},
            {".*", "button Server", "sheet Add a server", ""},
            {".*", "button Files", "file", ""},
            {"home|note|bar|transfers|settings", "button Podcast", "sheet Find a podcast", ""},
            {".*", "button Link", "sheet Add a link", ""},
            {"settings", "button Sync through a server", "sheet Add a server", ""},
            {".*", "button Folder", "file", ""},
            {".*", "button Downloads", "sheet BitTorrent|sheet Browse a server", ""},
            {".*", "button Resume", "asks torrent", ""},
            {".*", "button Remove from queue", "pending=[]", ""},
            {".*", "button Pause", "transfer=\"\"", ""},
            {".*", "button Undo", "gone Undo", ""},
            // The shelves
            {".*", "button Add files", "file", ""},
            {"lookup", "button Search", "asks lookup", ""},
            {".*", "field Search.*", "focus", ""},
            {".*", "list Sort by", "sheet Last opened", ""},
            {".*", "button Hide finished", "hideDone=true", ""},
            {".*", "button Show finished", "hideDone=false", ""},
            {".*", "button List(  ·.*)?", "grid=false", ""},
            {".*", "button Grid(  ·.*)?", "grid=true", ""},
            {".*", "button More", "sheet Mark as finished", ""},
            {".*", "button Refresh", "asks feed", ""},
            {".*", "button All", "-", "what is chosen"},
            {".*", "button Show", "onlyFeed=\"https://f\" & gone g1", ""},
            {".*", "button Chat", "onlyFeed=\"https://g\" & gone e1", ""},
            {".*", "button Audiobooks  2", "tab=1", ""},
            {".*", "button Podcasts  2", "tab=2", ""},
            {".*", "button Clear the search", "gone Clear the search", ""},
            {"sort", "line Newest", "shut", ""},
            {"sort", "line Title", "order=1", ""},
            {"sort", "line Creator", "order=2", ""},
            {"sort", "line Last opened", "order=3", ""},
            // Settings
            {".*", "button Follow Omarchy theme", "desktopColors=true", ""},
            {".*", "button Pages like a book", "bookMode=1", ""},
            {".*", "button Skip interval.*", "jump=30 & sees 30 s", ""},
            {".*", "button Moving graphics", "lively=false", ""},
            {".*", "button Find missing titles and covers", "asks lookups", ""},
            {".*", "button Do this for new books", "lookOnline=true", ""},
            {".*", "button Sync folder.*", "file", ""},
            {".*", "button Sync now", "asks sync", ""},
            {".*", "button Turn off sync", "syncFolder=\"\" & gone Sync now", ""},
            {".*", "button (Back up library|Import backup)…", "file", ""},
            {".*", "button Keyboard shortcuts", "sheet Ctrl+Shift+O", ""},
            {".*", "button Welcome to Bookiro", "sheet Keep the lines you like", ""},
            // The player
            {"welcome 2", "button Play or pause", "changes", ""},
            {"welcome 2", "button Sleep timer", "sees 15 min", ""},
            {"welcome 2", "button Playback speed.*", "sees 1.5×", ""},
            {"welcome 2", "slider Position", "changes", "32 px in a picture of the player"},
            {"bar", "button Now playing( .*)?", "sheet playing", ""},
            {".*", "button Previous chapter", "at 20000", ""},
            {".*", "button Back 15 seconds", "at 10000", ""},
            {"playing.*", "button Play or pause", "sounds", ""},
            {".*", "button Play or pause", "plays talk/1.wav", ""},
            {".*", "button Forward 15 seconds", "at 40000", ""},
            {".*", "button Next chapter", "at 40000", ""},
            {".*", "slider Position( in chapter)?", "at 30000", "the arrow keys and the buttons beside it do the same"},
            {".*", "button Playback speed", "sheet 1.75×", ""},
            {".*", "button Sleep timer", "sheet End of chapter", ""},
            {".*", "button Close player", "track=null & silent", ""},
            {".*", "row First", "at 0", ""},
            {".*", "row Second", "at 20000", ""},
            {".*", "row Third", "at 40000", ""},
            {".*", "list Chapters", "sheet Third", ""},
            {".*", "list Bookmarks", "sheet 0:00:30", ""},
            {"playing", "button ☆  Bookmark", "audioMarks=[25000]", ""},
            {"playing marks", "button ☆  Bookmark", "audioMarks=[5000,25000,30000]", ""},
            {".*", "button 15 more minutes", "sleepLeft=1800000", ""},
            {"menu speed", "line 1×", "shut", ""},
            {"menu speed", "line 0.75×", "pace=0.75", ""}, {"menu speed", "line 1.25×", "pace=1.25", ""}, {"menu speed", "line 1.5×", "pace=1.5", ""},
            {"menu speed", "line 1.75×", "pace=1.75", ""}, {"menu speed", "line 2×", "pace=2", ""}, {"menu speed", "line 2.5×", "pace=2.5", ""},
            {"menu sleep", "line Off", "shut", ""},
            {"menu sleep", "line End of chapter", "sleepPick=-1", ""},
            {"menu sleep", "line 15 min", "sleepLeft=900000", ""}, {"menu sleep", "line 30 min", "sleepLeft=1800000", ""}, {"menu sleep", "line 45 min", "sleepLeft=2700000", ""},
            {"menu sleep", "line 60 min", "sleepLeft=3600000", ""}, {"menu sleep", "line 90 min", "sleepLeft=5400000", ""},
            // The reader
            {".*", "button Library.*", "book=null", ""},
            {".*", "button Contents  ·.*", "panel=true", ""},
            {".*", "button Find text or jump.*", "sheet Text or number", ""},
            {".*", "button Bookmark or highlight.*", "marked", "the button in the bar does the same"},
            {".*", "button Text and colors.*", "sheet Page color", ""},
            {".*", "button Full screen.*", "full", ""},
            {".*", "button Previous or next page.*#0", "back", ""},
            {".*", "button Previous or next page.*#1", "on", ""},
            {".*", "slider Position in the book", "half", ""},
            {".*", "text (readerText|print)", "-", "the page itself; pageTurn tests press and drag it"},
            {".*", "area hand", "-", "takes the corners and edges of the page; the page turn tests drag it"},
            {".*", "area (in )?(shade|side)", "-", "keeps presses from the page under the panel"},
            {"contents", "button Contents.*", "-", "what is chosen"},
            {"contents", "button Bookmarks.*", "panelTab=1", ""},
            {"bookmarks", "button Contents.*", "panelTab=0", ""},
            {"bookmarks", "button Bookmarks.*", "-", "what is chosen"},
            {"contents", "row One", "back", ""},
            {"contents", "row Two", "on", ""},
            {"bookmarks", "button Remove", "marks=[]", ""},
            {"type", "button (Text size|Zoom) −", "typeSize=20 & sees 20", ""},
            {"type", "button (Text size|Zoom) \\+", "typeSize=24 & sees 24", ""},
            {"type comic", "button Zoom −", "sees 100%", ""},
            {"type comic", "button Zoom \\+", "sees 150%", ""},
            {"type", "button (Serif|Normal|Book)", "-", "what is chosen"},
            {"type", "button Sans", "typeface=1", ""},
            {"type", "button Mono", "typeface=2", ""},
            {"type", "button Tight", "leading=1.2", ""},
            {"type", "button Airy", "leading=1.7", ""},
            {"type", "button Scroll", "bookMode=0", ""},
            {".*", "button Page color 1", "-", "what is chosen"},
            {"type.*", "button Page color 2", "paper=1", ""}, {"type.*", "button Page color 3", "paper=2", ""}, {"type.*", "button Page color 4", "paper=3", ""},
            {"finder", "field .*", "-", "it has the keyboard from the start"},
            {"finder", "row found#0", "shut & back", ""},
            {"finder", "row found#1", "shut & on", ""},
            // Sheets
            {"consent", "button OK", "shut & asks torrent", ""},
            {"restore", "button OK", "shut & asks restore", ""},
            {".*", "button (OK|Cancel)", "shut", ""},
            {"details", "field Title", "-", "it has the keyboard from the start"},
            {".*", "field .*", "focus", ""},
            {"choices", "row .*#[01]", "shut & asks feed", ""},
            {".*", "check Change only the cover", "checked", ""},
            {".*", "tap in onlyCover", "-", "the mark of the check box, which is pressed as a whole"},
            {".*", "button Found, Her", "shut & asks cover", ""},
            {"menu book", "line Read", "book Novel", ""},
            {"menu episode", "line Play", "plays e1", ""},
            {".*", "line Mark as finished", "sees Undo", ""},
            {".*", "line Edit title and creator…", "sheet Cancel", ""},
            {".*", "line Find title and cover online…", "sheet Change only the cover", ""},
            {".*", "line Remove from library", "shelf 8", ""},
            {".*", "line Delete download", "sees could not be deleted", "the file here is not one that Bookiro has fetched"},
            {".*", "line Stop following Show", "shelf 7", ""},
            {"menu add", "line (Files|Folder)", "file", ""},
            {"menu add", "line Link", "sheet Add a link", ""},
            {"menu add", "line Podcast", "sheet Find a podcast", ""},
            {"menu add", "line Book catalog", "sheet Open a book catalog", ""},
            {"menu add", "line Server", "sheet Add a server|sheet Follow this folder|sheet Following this folder", ""},
            {"menu add", "line Downloads", "sheet Nothing is being downloaded.*|sheet Browse a server", ""},
            // The introduction
            {"welcome.*", "button (Skip|Done)", "shut", ""},
            {"welcome.*", "button Mark", "step 1", ""}, {"welcome.*", "button Read", "step 0", ""}, {"welcome.*", "button Listen", "step 2", ""},
            {"welcome.*", "button Sync", "step 4", ""}, {"welcome.*", "button Start", "step 5", ""},
            {"welcome.*", "button Next", "step +", ""}, {"welcome.*", "button Back", "step -", ""},
            {"welcome.*", "button Add a folder", "file", ""},
            {"welcome.*", "button Follow a podcast", "sheet Podcast name", ""},
            {"welcome.*", "button Omarchy theme", "desktopColors=true", ""},
            {"welcome.*", "button Bookiro", "-", "what is chosen"},
            {"welcome 1", "(text|area) in welcomePage", "changes", "the text is covered by what follows the finger over it"},
            {"welcome 3", "area in Welcome", "changes", ""},
            {"welcome.*", "button (Text size .|Page color .)", "changes", ""},
            {"welcome 2", "button Audiobook", "-", "what is chosen"},
            {"welcome 2", "button Podcast", "sees Episode", ""},
        };
        return all;
    }
    static const Purpose *purposeOf(const QString &place, const QString &control, int nth) {
        for (const auto &each : purposes()) {
            const QString pattern = QString::fromUtf8(each.control);
            const auto fits = [](const QString &like, const QString &text) { return QRegularExpression("^(?:" + like + ")$").match(text).hasMatch(); };
            if (fits(each.place, place) && fits(pattern, pattern.contains('#') ? control + '#' + QString::number(nth) : control)) return &each;
        }
        return nullptr;
    }
    // How it is before the press.
    struct Before {
        QStringList words, asked;
        double place;
        int step;
        QImage picture;
    };
    static QStringList askedOf(FakeWorker &worker) {
        QFile file(worker.dir.filePath("asked"));
        return file.open(QFile::ReadOnly) ? QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts) : QStringList();
    }
    static int stepOf(Stage &app) {
        auto *sheet = app.window->findChild<QObject *>("welcome")->property("item").value<QObject *>();
        return sheet ? sheet->property("index").toInt() : -1;
    }
    static Before now(Stage &app, FakeWorker &worker) {
        Before all{{}, askedOf(worker), placeIn(app), stepOf(app), {}};
        words(front(shownIn(app)), all.words);
        return all;
    }
    static bool happened(Stage &app, FakeWorker &worker, const Before &before, QQuickItem *it, const QString &effect) {
        for (const auto &either : effect.split('|')) {
            bool all = true;
            for (const auto &each : either.split(" & ")) all = all && one(app, worker, before, it, each);
            if (all) return true;
        }
        return false;
    }
    static bool one(Stage &app, FakeWorker &worker, const Before &before, QQuickItem *it, const QString &effect) {
        auto *w = app.window;
        auto *window = shownIn(app);
        const QString what = effect.section(' ', 0, 0), rest = effect.section(' ', 1);
        const auto opened = [&] { return front(window) != window->contentItem(); };
        const auto seen = [&](const QString &text) {
            QStringList found;
            words(front(window), found);
            return std::any_of(found.begin(), found.end(), [&](const QString &each) { return each.contains(text); });
        };
        const auto fact = [&](const QString &name) {
            auto value = w->property(name.toUtf8());
            if (value.metaType() == QMetaType::fromType<QJSValue>()) value = value.value<QJSValue>().toVariant();
            return value;
        };
        const auto titleOf = [&](const char *name) { return BookiroTests::titleOf(app, name); };
        if (effect == "shut") return !opened();
        if (effect == "file") return !choosers(app).isEmpty();
        if (effect == "focus") return it && it->hasActiveFocus();
        if (effect == "checked") return it && it->property("checked").toBool();
        if (effect == "silent") return fact("playState").toString() != "Playing";
        if (effect == "hidden") return !window->isVisible();
        if (effect == "full") return w->visibility() == QWindow::FullScreen;
        if (what == "marks") return fact("marks").toList().size() == rest.toInt();
        if (effect == "marked") return !fact("marks").toList().isEmpty();
        if (effect == "back") return placeIn(app) >= 0 && placeIn(app) < before.place - 0.0001;
        if (effect == "on") return placeIn(app) > before.place + 0.0001;
        if (effect == "half") return qAbs(placeIn(app) - 0.5) < 0.06;
        if (effect == "changes") {
            if (before.picture.isNull()) return false;
            const auto fresh = window->grabWindow();
            int moved = 0;
            for (int y = 0; y < fresh.height(); y += 2) for (int x = 0; x < fresh.width(); x += 2) moved += fresh.pixel(x, y) != before.picture.pixel(x, y);
            return moved > 60;
        }
        if (what == "book") return !asking(app) && !titleOf("book").isEmpty() && (rest == "*" || titleOf("book") == rest) && fact("doc").toMap().contains("count");
        if (what == "sounds") return sounding(app);
        if (what == "plays") return !asking(app) && (rest == "*" || titleOf("track") == rest) && !titleOf("track").isEmpty() && sounding(app);
        if (what == "at") return near(app, rest.toDouble());
        if (what == "sees") return seen(rest);
        if (what == "gone") return !seen(rest);
        if (what == "sheet") return opened() && (rest == "playing" ? w->findChild<QObject *>("nowPlaying")->property("opened").toBool() : seen(rest));
        if (what == "asks") {
            const auto asked = askedOf(worker);
            return asked.size() > before.asked.size() && asked.mid(before.asked.size()).contains(rest);
        }
        if (what == "shelf") return app.backend.library().size() == rest.toInt();
        if (what == "step") return !opened() ? false : rest == "+" ? stepOf(app) == before.step + 1 : rest == "-" ? stepOf(app) == before.step - 1 : stepOf(app) == rest.toInt();
        const int at = effect.indexOf('=');
        if (at < 0) return false;
        const auto value = fact(effect.left(at));
        const auto wanted = QJsonDocument::fromJson("[" + effect.mid(at + 1).toUtf8() + "]").array().first();
        if (wanted.isNull()) return value.isNull() || value.toMap().isEmpty();
        if (wanted.isArray()) {
            const auto list = value.toList();
            if (list.size() != wanted.toArray().size()) return false;
            for (int i = 0; i < list.size(); ++i) if (qAbs(list[i].toDouble() - wanted.toArray()[i].toDouble()) > 900) return false;
            return true;
        }
        if (wanted.isDouble()) return qAbs(value.toDouble() - wanted.toDouble()) < 0.001 || (wanted.toDouble() > 100000 && qAbs(value.toDouble() - wanted.toDouble()) < 3000);
        return value == wanted.toVariant();
    }
    // Tab to it, or to the list or menu it is in and then the arrows.
    static bool reach(QQuickItem *it) {
        auto *window = it->window();
        QPointer<QQuickItem> held(it);
        const auto lister = [&]() -> QQuickItem * {
            if (it->inherits("QQuickButton")) return nullptr; // one inside a row
            for (auto *up = it->parentItem(); up; up = up->parentItem()) if (up->inherits("QQuickItemView") && up->property("activeFocusOnTab").toBool() && up->property("count").toInt()) return up;
            return nullptr;
        };
        if (it->inherits("QQuickMenuItem") || (it->inherits("QQuickItemDelegate") && !lister())) {
            for (int i = 0; held && i < 20 && !it->hasActiveFocus() && !it->property("highlighted").toBool(); ++i) QTest::keyClick(window, Qt::Key_Down);
            if (held && (it->hasActiveFocus() || it->property("highlighted").toBool())) return true;
        }
        const auto at = [&](QQuickItem *list) {
            auto *row = list->property("currentItem").value<QQuickItem *>();
            return row && (row == it || row->isAncestorOf(it));
        };
        for (int i = 0; held && i < 90 && !it->hasActiveFocus(); ++i) {
            QTest::keyClick(window, Qt::Key_Tab);
            auto *list = held ? lister() : nullptr;
            if (!list || !list->hasActiveFocus()) continue;
            const bool grid = list->inherits("QQuickGridView");
            for (int k = 0; held && k < 18 && !at(list); ++k) QTest::keyClick(window, k < 9 ? (grid ? Qt::Key_Left : Qt::Key_Up) : grid ? Qt::Key_Right : Qt::Key_Down);
            return held && at(list);
        }
        return held && it->hasActiveFocus();
    }

private slots:
    // What a finger and a pen get from a book, a recording and an episode: a tap
    // opens, holding on or the button in the corner asks, and a scroll does neither.
    void aFingerOpensAsksAndScrolls_data() {
        QTest::addColumn<QString>("view");
        const bool whole = qEnvironmentVariableIsSet("BOOKIRO_SWEEP");
        for (const char *view : {"480", "1300", "900", "compact"}) if (whole || view == QString("480")) QTest::newRow(view) << QString(view);
    }
    void aFingerOpensAsksAndScrolls() {
        QFETCH(QString, view);
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("muteForTest", true);
        shelf(app, worker);
        auto *screen = QTest::createTouchDevice();
        QPointingDevice pen("pen", 77, QInputDevice::DeviceType::Stylus, QPointingDevice::PointerType::Pen, QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1, 3);
        const auto touch = [&](QPointF at, int hold = 20) {
            QTest::touchEvent(shownIn(app), screen).press(0, at.toPoint(), shownIn(app));
            QTest::qWait(hold);
            QTest::touchEvent(shownIn(app), screen).release(0, at.toPoint(), shownIn(app));
            QTest::qWait(400);
        };
        // As from the system: what the tablet event does not take comes again as a mouse.
        const auto draw = [&](QPointF at, Qt::MouseButton button) {
            const auto global = shownIn(app)->mapToGlobal(at);
            for (const bool down : {true, false}) {
                QTabletEvent tablet(down ? QEvent::TabletPress : QEvent::TabletRelease, &pen, at, global, down ? 0.5 : 0, 0, 0, 0, 0, 0, {}, button, down ? button : Qt::NoButton);
                tablet.ignore();
                QCoreApplication::sendEvent(shownIn(app), &tablet);
                QMouseEvent mouse(down ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease, at, at, global, button, down ? button : Qt::NoButton, {}, &pen);
                if (!tablet.isAccepted()) QCoreApplication::sendEvent(shownIn(app), &mouse);
                QTest::qWait(30);
            }
            QTest::qWait(400);
        };
        const auto sheet = [&] { return asking(app); };
        const auto found = [&](const QString &key) -> QQuickItem * {
            for (const auto &each : controls(app)) if (each.key().startsWith(key)) return each.item;
            return nullptr;
        };
        // The sweep takes every shelf.
        const QStringList all{"home", "books grid", "audio list", "books list", "podcasts", "audio grid"};
        const bool whole = qEnvironmentVariableIsSet("BOOKIRO_SWEEP");
        for (const QString &place : whole ? all : all.mid(1, 1)) {
            const bool book = place.startsWith("books"), talk = place.startsWith("audio");
            const QString title = book ? "Novel" : talk ? "talk/1.wav" : place == "home" ? "talk/2.wav" : "e1";
            const char *kept = book ? "book" : "track";
            QPointF at;
            const auto told = [&](const char *what) { return qPrintable(place + ": " + what); };
            const auto show = [&] {
                if (!go(app, worker, view, place)) return false;
                if (place == "home") {
                    for (const auto &row : app.backend.library()) if (row.toMap()["title"] == title) app.window->setProperty("activity", QVariantList{row.toMap()["key"]});
                    QTest::qWait(200);
                }
                auto *it = found("button " + title + ",");
                if (it) reveal(it);
                if (it) at = it->mapToScene({it->width() / 2, it->height() / 2});
                return it && titleOf(app, kept).isEmpty() && !sheet();
            };
            for (const bool drawn : {false, true}) {
                QVERIFY2(show(), told("not shown"));
                drawn ? draw(at, Qt::LeftButton) : touch(at);
                QTRY_COMPARE(titleOf(app, kept), title);
                QVERIFY2(!sheet(), told("a tap brings the menu as well"));
                // A menu lying unseen under the player kept Escape to itself.
                if (book || app.window->findChild<QObject *>("nowPlaying")->property("visible").toBool()) {
                    QTest::keyClick(shownIn(app), Qt::Key_Escape);
                    QTRY_VERIFY2(book ? titleOf(app, kept).isEmpty() : !app.window->findChild<QObject *>("nowPlaying")->property("visible").toBool(), told("Escape does not go back"));
                }
                // Home in a narrow window lists what was opened last, and offers no menu.
                if (place == "home" && view != "1300" && view != "900") continue;
                QVERIFY2(show(), told("not shown"));
                drawn ? draw(at, Qt::RightButton) : touch(at, 1000);
                QVERIFY2(sheet(), told("no way to the menu"));
                QCOMPARE(titleOf(app, kept), QString());
            }
            if (place == "home") continue;
            QVERIFY2(show(), told("not shown"));
            auto *more = found("button More");
            QVERIFY2(more, told("no button for the menu after a touch"));
            touch(more->mapToScene({more->width() / 2, more->height() / 2}));
            QVERIFY2(sheet(), told("the button does not ask"));
            QCOMPARE(titleOf(app, kept), QString());
        }
        // The empty ground of a shelf, and the page of a book, are not a way back.
        QVERIFY(go(app, worker, view, "books grid"));
        touch(QPointF(shownIn(app)->width() - 12, shownIn(app)->height() * 0.6));
        QCOMPARE(app.window->property("route").toInt(), 0);
        QVERIFY(go(app, worker, view, "read book"));
        touch(QPointF(shownIn(app)->width() / 2, shownIn(app)->height() / 2));
        QCOMPARE(titleOf(app, "book"), QString("Novel"));
    }
    void aFingerScrollsWithoutOpening_data() { aFingerOpensAsksAndScrolls_data(); }
    void aFingerScrollsWithoutOpening() {
        QFETCH(QString, view);
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVariantList rows;
        for (int kind = 0; kind < 3; ++kind) for (int i = 0; i < 60; ++i) rows << media(QString("/x/%1-%2").arg(kind).arg(i), kind, {{"title", QString("T%1").arg(i)}});
        fetch(app, worker, rows, "acquire");
        if (view == "compact") run(app, "present", true);
        else app.window->resize(view.toInt(), 800);
        auto *window = shownIn(app);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *screen = QTest::createTouchDevice();
        for (int tab = 0; tab < 3; ++tab) for (const bool grid : {true, false}) {
            if (tab && !qEnvironmentVariableIsSet("BOOKIRO_SWEEP")) break; // the sweep takes every shelf
            const int rest = grid == (tab == 1) ? 15 : 1000;
            run(app, "visit", tab);
            app.window->setProperty("grid", grid);
            QTest::qWait(300);
            auto *shelf = item(window->contentItem(), "shelf");
            QVERIFY(shelf);
            const double from = shelf->property("contentY").toDouble();
            QPoint at(window->width() / 2, window->height() * 3 / 4);
            QTest::touchEvent(window, screen).press(0, at, window);
            for (int i = 0; i < 12; ++i) {
                at.ry() -= 15;
                QTest::qWait(15);
                QTest::touchEvent(window, screen).move(0, at, window);
            }
            QTest::qWait(rest); // a finger that stops on the way does not ask either
            QTest::touchEvent(window, screen).release(0, at, window);
            QTest::qWait(300);
            const auto what = QString("tab %1, grid %2, rest %3: from %4 to %5").arg(tab).arg(grid).arg(rest).arg(from).arg(shelf->property("contentY").toDouble());
            QVERIFY2(shelf->property("contentY").toDouble() > from + 80, qPrintable(what));
            QVERIFY2(front(window) == window->contentItem(), qPrintable(what));
            QVERIFY(titleOf(app, "book").isEmpty() && titleOf(app, "track").isEmpty());
        }
    }
    // What looks for a finger lies on top of everything, and a mouse must not notice.
    void theWheelAndTheCursorReachTheShelf() {
        FakeWorker worker(answers());
        Stage app;
        QVERIFY(app.ready());
        QVariantList rows;
        for (int i = 0; i < 60; ++i) rows << media(QString("/x/%1").arg(i), 0, {{"title", QString("T%1").arg(i)}});
        fetch(app, worker, rows, "acquire");
        for (const QString &view : {"900", "compact"}) for (const bool grid : {true, false}) {
            app.window->resize(900, 800);
            // A panel that is open closes when it is asked for again.
            if (app.window->property("compact").toBool() != (view == "compact")) run(app, "present", view == "compact");
            run(app, "visit", 0);
            app.window->setProperty("grid", grid);
            auto *window = shownIn(app);
            QVERIFY2(window->isVisible(), qPrintable(QString("%1, grid %2: hidden").arg(view).arg(grid)));
            QVERIFY(QTest::qWaitForWindowExposed(window));
            const auto what = QString("%1, grid %2").arg(view).arg(grid);
            const auto asks = [&] {
                int n = 0;
                for (const auto &each : controls(app)) n += each.key() == "button More" && each.item->opacity() > 0;
                return n;
            };
            QTest::mouseMove(window, {2, 2});
            QTest::qWait(400);
            auto *shelf = item(window->contentItem(), "shelf");
            QVERIFY(shelf);
            const int before = asks();
            QPoint at;
            for (const auto &each : controls(app)) if (at.isNull() && each.key().startsWith("button T") && shelf->contains(shelf->mapFromScene(each.middle()))) at = each.middle().toPoint();
            QVERIFY2(!at.isNull(), qPrintable(what + ": no card"));
            QTest::mouseMove(window, at);
            QTRY_VERIFY2(asks() > before, qPrintable(what + ": the card does not notice the cursor"));
            const double from = shelf->property("contentY").toDouble();
            rollWheel(window, at, {0, -240});
            QTRY_VERIFY2(shelf->property("contentY").toDouble() > from + 20, qPrintable(what + ": the wheel does nothing"));
        }
    }
    // Tab comes to a list as to a button, the arrows go through it and Enter chooses.
    void theKeyboardGoesIntoLists_data() {
        QTest::addColumn<QString>("place");
        QTest::addColumn<QString>("key");
        QTest::addColumn<int>("nth");
        QTest::addColumn<QString>("effect");
        QTest::newRow("shelf") << "books grid" << "button Other, Someone" << 0 << "book Other";
        QTest::newRow("contents") << "contents" << "row in side" << 1 << "on";
        QTest::newRow("bookmarks") << "bookmarks" << "row in side" << 0 << "back";
        QTest::newRow("chapters") << "playing" << "row Third" << 0 << "at 40000";
        QTest::newRow("podcasts found") << "choices" << "row Pod B" << 0 << "asks feed";
    }
    void theKeyboardGoesIntoLists() {
        QFETCH(QString, place);
        QFETCH(QString, key);
        QFETCH(int, nth);
        QFETCH(QString, effect);
        FakeWorker worker("open(here + '/asked', 'a').write(job['op'] + '\\n')\n" + answers());
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("muteForTest", true);
        shelf(app, worker);
        write(worker.dir.filePath("feed.json"), "{\"rows\":[]}");
        for (const auto enter : {Qt::Key_Return, Qt::Key_Enter}) {
            if (enter == Qt::Key_Enter && place != "books grid") break; // the shelf has a handler for each
            QVERIFY(go(app, worker, "1300", place));
            QList<Control> same;
            for (const auto &each : controls(app)) if (each.key().startsWith(key)) same << each;
            QVERIFY(same.size() > nth);
            QPointer<QQuickItem> it = same[nth].item;
            const auto before = now(app, worker);
            QVERIFY(!happened(app, worker, before, it, effect));
            QVERIFY2(reach(it), "the keyboard does not get there");
            QTest::keyClick(shownIn(app), enter);
            QTRY_VERIFY(happened(app, worker, before, it, effect));
        }
    }
    // Presses everything there is to press, as a person does, and looks for
    // what it is there for. Too long to run in one go, so CMake runs a part of
    // it at a time: BOOKIRO_SWEEP is the view, the way and the part, such as
    // "480 touch 1/2".
    void everyControlDoesWhatItSays_data() {
        QTest::addColumn<QString>("asked");
        const auto asked = qEnvironmentVariable("BOOKIRO_SWEEP");
        // The presses take minutes: `bin/test -C Sweep -L sweep -j12`. Every run
        // looks for controls that are not in the table, too small or covered.
        if (asked.isEmpty()) QTest::newRow("1300") << QString("1300 look 1/1");
        else QTest::newRow(qPrintable(asked)) << asked;
    }
    void everyControlDoesWhatItSays() {
        QFETCH(QString, asked);
        const auto wish = asked.split(' ');
        QCOMPARE(wish.size(), 3);
        const QString view = wish[0], how = wish[1];
        const int part = wish[2].section('/', 0, 0).toInt(), parts = wish[2].section('/', 1).toInt();
        const QString only = qEnvironmentVariable("BOOKIRO_ONLY");
        FakeWorker worker("open(here + '/asked', 'a').write(job['op'] + '\\n')\nif job['op'] == 'torrent': time.sleep(60)\n" + answers());
        Stage app;
        QVERIFY(app.ready());
        app.window->setProperty("muteForTest", true);
        shelf(app, worker);
        for (const char *op : {"feed", "sync"}) write(worker.dir.filePath(QString(op) + ".json"), "{\"rows\":[]}");
        write(worker.dir.filePath("lookups.json"), "{\"found\":[]}");
        auto *screen = QTest::createTouchDevice();
        QStringList wrong, left;
        int pressed = 0;
        const bool narrow = view == "480" || view == "compact";
        const auto rest = qScopeGuard([] { settle = 260; });
        if (how == "look") settle = 40; // and nothing moves
        for (const QString &place : places()) {
            if (parts > 1 && places().indexOf(place) % parts != part - 1) continue;
            if (!only.isEmpty() && !QRegularExpression(only.section(" | ", 0, 0)).match(place).hasMatch()) continue;
            if (narrow && place == "menu add") continue; // tiles on Home do this
            if (!go(app, worker, view, place)) { wrong << place + ": cannot be shown"; continue; }
            QHash<QString, int> seen;
            struct One { QString key; int nth; Control control; };
            QList<One> all;
            for (const auto &each : controls(app)) all << One{each.key(), seen[each.key()]++, each};
            for (const auto &[key, nth, control] : all) {
                const QString label = QString("%1 | %2#%3").arg(place, key).arg(nth);
                const auto *purpose = purposeOf(place, key, nth);
                if (!purpose) { wrong << label + ": nobody has said what it is for"; continue; }
                QString effect = QString::fromUtf8(purpose->effect);
                if (view == "compact" && effect == "compact=true") effect = "compact=false";
                if (effect == "-" || !QRegularExpression(only.section(" | ", 1)).match(key).hasMatch()) continue;
                const bool look = how == "look", typed = !look && how != "mouse" && how != "touch";
                if (typed && (key.startsWith("slider") || key.startsWith("area") || key.startsWith("tap") || key.startsWith("text") || key.startsWith("field") || key == "button More" || key == "button Get all in this folder" || (place == "queue" && (key == "button Get this first" || key == "button Cancel")))) continue; // the menu key does what More does
                if (!look) {
                    app.warnings.clear();
                    for (auto *each : app.window->findChildren<QObject *>()) if (chooser(each)) QMetaObject::invokeMethod(each, "close");
                }
                if (!look && !go(app, worker, view, place)) { wrong << label + ": cannot be shown again"; continue; }
                QList<Control> same;
                if (look) { if (control.item) same << control; }
                else for (const auto &each : controls(app)) if (each.key() == key) same << each;
                if (same.size() <= (look ? 0 : nth)) { left << label; continue; }
                const auto &one = same[look ? 0 : nth];
                QPointer<QQuickItem> it = one.item;
                auto *cards = item(shownIn(app)->contentItem(), "shelf");
                if (how == "space" && cards && cards->isAncestorOf(it)) continue; // the space bar plays there, Enter opens
                auto *folder = item(front(shownIn(app)), "serverFolder");
                if (typed && folder && folder->isAncestorOf(it) && (how == "space") != key.startsWith("check")) continue; // Space selects there, Enter opens
                const auto was = one.middle();
                reveal(it);
                if (!look || one.middle() != was) QTest::qWait(20);
                if (!it) { left << label; continue; }
                auto *window = it->window();
                auto before = look ? Before{} : now(app, worker);
                const auto at = one.middle();
                if (!typed) {
                    auto *hit = topmost(window->contentItem(), at);
                    if (hit != it && !(hit && it->isAncestorOf(hit)) && !*purpose->why && place != "note") wrong << label + ": covered by " + (hit ? QString("%1 %2, %3 x %4").arg(hit->metaObject()->className(), nameOf(hit)).arg(hit->width()).arg(hit->height()) : "nothing");
                    if (hit != it && !(hit && it->isAncestorOf(hit)) && (*purpose->why || place == "note")) continue; // the note goes by itself
                    if (qMin(it->width(), it->height()) < 43.5 && !*purpose->why) wrong << label + QString(": only %1 x %2").arg(it->width()).arg(it->height());
                }
                if (look) { ++pressed; continue; }
                // Away from the middle first, where it may be from the last time.
                if (effect == "changes" && key.startsWith("slider")) {
                    QTest::mouseClick(window, Qt::LeftButton, {}, it->mapToScene({it->width() / 4, it->height() / 2}).toPoint());
                    QTest::qWait(300);
                }
                if (effect == "changes") before.picture = window->grabWindow();
                if (effect == "focus" && it->hasActiveFocus()) continue;
                if (happened(app, worker, before, it, effect)) { wrong << label + ": so already, " + effect; continue; }
                if (how == "mouse") QTest::mouseClick(window, Qt::LeftButton, {}, at.toPoint());
                else if (how == "touch") {
                    QTest::touchEvent(window, screen).press(0, at.toPoint(), window);
                    QTest::qWait(20);
                    QTest::touchEvent(window, screen).release(0, at.toPoint(), window);
                } else {
                    if (!reach(it)) { wrong << label + ": the keyboard does not get there"; continue; }
                    if (effect == "changes") before.picture = window->grabWindow();
                    QTest::keyClick(window, how == "enter" ? Qt::Key_Return : how == "keypad" ? Qt::Key_Enter : Qt::Key_Space);
                }
                ++pressed;
                if (!QTest::qWaitFor([&] { return happened(app, worker, before, it, effect); }, 2500)) wrong << label + QString(": did not come to %1, %2 from %3").arg(effect).arg(placeIn(app)).arg(before.place);
                QTest::qWait(30);
                if (!app.warnings.isEmpty()) wrong << label + ": " + app.warnings.join(' ');
            }
        }
        qInfo().noquote() << pressed << (how == "look" ? "controls seen," : "controls pressed,") << left.size() << "gone when shown again" << left.join("; ");
        QVERIFY2(wrong.isEmpty(), qPrintable('\n' + wrong.join('\n')));
        QVERIFY(pressed > 0);
    }
};

QTEST_MAIN(BookiroTests)
#include "bookiro_tests.moc"
