#include <QSignalSpy>
#include <QDir>
#include <QFile>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <csignal>
#include <memory>

#include "backend.h"
#include "media.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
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
        engine.load(QUrl("qrc:/Main.qml"));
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
    function toggle() { playState = playState === "Playing" ? "Paused" : "Playing" }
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
        engine.load(QUrl("qrc:/Main.qml"));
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
        engine.load(QUrl("qrc:/Main.qml"));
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
        engine.load(QUrl("qrc:/Main.qml"));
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
        auto *menu = app.window->findChild<QObject *>("itemMenu");
        QVERIFY(menu);
        QCursor::setPos(app.window->mapToGlobal(QPoint(20, 20)));
        QTest::qWait(150);
        const QPoint finger(620, 300);
        std::unique_ptr<QPointingDevice> screen(QTest::createTouchDevice());
        QTest::touchEvent(app.window, screen.get()).press(0, finger);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(), 2000);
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
};

QTEST_MAIN(BookiroTests)
#include "bookiro_tests.moc"
