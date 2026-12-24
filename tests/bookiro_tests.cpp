#include <QSignalSpy>
#include <QDir>
#include <QFile>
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

#include "backend.h"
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
};

QTEST_MAIN(BookiroTests)
#include "bookiro_tests.moc"
