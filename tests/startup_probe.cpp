// Loaded into Bookiro by tests/startup_bench.py (LD_PRELOAD), so that any
// build is timed by the same code and the app carries none of it. Prints
// monotonic nanoseconds, which the script compares with the time of launch.
#include <QCoreApplication>
#include <QFile>
#include <QMetaMethod>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <cstdio>
#include <ctime>
#include <functional>
#include <unistd.h>

namespace {

void mark(const QByteArray &what) {
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    std::printf("%s %lld\n", what.constData(), now.tv_sec * 1000000000LL + now.tv_nsec);
    std::fflush(stdout);
}

QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name) return child;
        if (auto *found = item(child, name)) return found;
    }
    return nullptr;
}

class Probe : public QObject {
public:
    Probe() : QObject(qApp) {
        mark("app");
        qApp->installEventFilter(this);
        quiet.setSingleShot(true);
        quiet.setInterval(300);
        connect(&quiet, &QTimer::timeout, this, [this] { settled(); });
        poll.setInterval(1);
        connect(&poll, &QTimer::timeout, this, [this] { check(); });
    }
    bool eventFilter(QObject *object, QEvent *event) override {
        if (!window && event->type() == QEvent::PlatformSurface)
            if (auto *found = qobject_cast<QQuickWindow *>(object); found && found->objectName() != "pocket") follow(found);
        return false;
    }

private:
    void follow(QQuickWindow *found) {
        window = found;
        mark("window");
        connect(window, &QQuickWindow::frameSwapped, this, [this] {
            mark(frames++ ? "frame" : "first");
            // The first turn of the event loop after the frame can take a key.
            if (frames == 1) QTimer::singleShot(0, this, [] { mark("interactive"); });
            quiet.start();
            if (shown.isEmpty()) return;
            mark(shown + ".shown");
            shown.clear();
        });
    }
    void begin(const QByteArray &what, std::function<bool()> done) {
        quiet.stop();
        waiting = what;
        ready = done;
        mark(what + ".asked");
    }
    void check() {
        if (!ready()) return;
        poll.stop();
        shown = waiting;
        mark(waiting + ".ready");
        // Playing draws all the time, and nothing would ever settle.
        if (waiting.endsWith('p')) QMetaObject::invokeMethod(window, "playPause");
        waiting.clear();
        quiet.start();
        window->update();
    }
    void open(int kind) {
        auto *backend = qmlEngine(window)->rootContext()->contextProperty("backend").value<QObject *>();
        for (const auto &row : backend->property("library").toList())
            if (row.toMap()["kind"].toInt() == kind) {
                QMetaObject::invokeMethod(window, "openItem", Q_ARG(QVariant, row));
                break;
            }
    }
    void run(char what) {
        const QByteArray name = QByteArray::number(step) + what;
        if (what == 'b') {
            begin(name, [this] {
                // The scrolling text, or the page to the left in the book.
                auto *page = item(window->contentItem(), "firstPage");
                auto *text = item(page && page->isVisible() ? page : window->contentItem(), page && page->isVisible() ? "print" : "readerText");
                return text && text->property("length").toInt() > 0;
            });
            open(0);
        } else if (what == 'p') {
            window->setProperty("muteForTest", true);
            begin(name, [this] { return window->property("mediaPosition").toInt() > 0; });
            open(1);
        } else if (what == 'e') {
            begin(name, [this] { return window->property("book").isNull() || !window->property("book").isValid(); });
            QMetaObject::invokeMethod(window, "back");
        } else {
            begin(name, [] { return true; });
            QMetaObject::invokeMethod(window, "visit", Q_ARG(QVariant, QVariant(what - '0')));
        }
        mark(name + ".returned");
        poll.start();
        check();
    }
    void settled() {
        if (step == 0) {
            mark("settled");
            memory();
        }
        const QByteArray script = qgetenv("PROBE_STEPS");
        if (step < script.size()) {
            run(script[step++]);
            return;
        }
        if (step) memory();
        ::_exit(0);
    }
    void memory() {
        QFile status("/proc/self/status");
        if (status.open(QIODevice::ReadOnly))
            for (const auto &line : status.readAll().split('\n'))
                if (line.startsWith("VmHWM") || line.startsWith("RssAnon")) std::printf("%s\n", line.constData());
        std::fflush(stdout);
    }
    QQuickWindow *window = nullptr;
    QTimer quiet, poll;
    int frames = 0, step = 0;
    QByteArray waiting, shown;
    std::function<bool()> ready;
};

void start() { new Probe; }

} // namespace

Q_COREAPP_STARTUP_FUNCTION(start)
