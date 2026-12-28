// Draws a QML file on the graphics chip into a texture, through the same scene
// graph as a window but without one, and times each frame. Animations follow a
// clock that moves one frame at a time, so a film strip is the same every run.
#include <QAbstractAnimation>
#include <QAnimationDriver>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickGraphicsConfiguration>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSet>
#include <QOpenGLContext>
#include <QPauseAnimation>
#include <QTemporaryFile>
#include <QThread>
#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <rhi/qrhi.h>
#include "backend.h"
#include "theme.h"
#include "translator.h"
#include "waveform.h"
#include <sys/prctl.h>
#include <time.h>

namespace {

class Clock : public QAnimationDriver {
public:
    void step(double ms) { now += ms; advance(); }
    void advance() override { advanceAnimation(); }
    // Qt counts from when the first of the running animations began.
    void start() override { began = now; QAnimationDriver::start(); }
    qint64 elapsed() const override { return qRound64(now - began); }
    double now = 0, began = 0;
};

struct Frame { double at, cpu, wall, gpu; int run; bool first; };

double threadMs() {
    timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

// What the kernel says this process holds on the graphics chip, and in main memory.
QString memory() {
    qint64 total = 0, resident = 0;
    QSet<QByteArray> clients;
    for (const auto &info : QDir("/proc/self/fdinfo").entryInfoList(QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const auto lines = file.readAll().split('\n');
        QByteArray client;
        for (const auto &line : lines) if (line.startsWith("drm-client-id:")) client = line.mid(14).trimmed();
        if (client.isEmpty() || clients.contains(client)) continue;
        clients << client;
        for (const auto &line : lines) {
            const auto words = line.simplified().split(' ');
            if (words.size() < 2) continue;
            const qint64 kib = words[1].toLongLong() * (words.value(2) == "MiB" ? 1024 : 1);
            if (line.startsWith("drm-total-") && !line.contains("cycles")) total += kib;
            if (line.startsWith("drm-resident-")) resident += kib;
        }
    }
    QByteArray rss = "?";
    QFile status("/proc/self/status");
    if (status.open(QIODevice::ReadOnly))
        for (const auto &line : status.readAll().split('\n')) if (line.startsWith("VmRSS")) rss = line.mid(6).simplified();
    return QString("GPU buffers %1 MiB (resident %2 MiB), process RSS %3")
        .arg(total / 1024.0, 0, 'f', 1).arg(resident / 1024.0, 0, 'f', 1).arg(QString::fromLatin1(rss));
}

QString spread(QList<double> values) {
    if (values.isEmpty()) return "      -";
    std::sort(values.begin(), values.end());
    const auto part = [&](double p) { return values[std::min<int>(values.size() - 1, int(p * values.size()))]; };
    return QString("median %1  95% %2  max %3").arg(part(.5), 6, 'f', 2).arg(part(.95), 6, 'f', 2).arg(values.last(), 6, 'f', 2);
}

} // namespace

int main(int argc, char *argv[]) {
    // Screen.devicePixelRatio must be what the window is drawn at.
    qputenv("QT_SCALE_FACTOR", "2");
    for (int i = 1; i + 1 < argc; ++i)
        if (!qstrcmp(argv[i], "--dpr")) qputenv("QT_SCALE_FACTOR", argv[i + 1]);
    bool software = false;
    for (int i = 1; i < argc; ++i) software |= !qstrcmp(argv[i], "--software");
    // Messages belong in the terminal, and a failure here is no crash to report.
    qputenv("QT_FORCE_STDERR_LOGGING", "1");
    prctl(PR_SET_DUMPABLE, 0);
    qunsetenv("DISPLAY");
    qunsetenv("WAYLAND_DISPLAY");
    // OpenGL, as Qt Quick picks by itself on Linux. On Wayland that is desktop
    // OpenGL and here it is ES, from the same driver on the same chip. EGLFS without a screen draws
    // through the render node, which has no access to displays, and is told to
    // leave the keyboard and mouse alone.
    QTemporaryFile kms;
    if (!kms.open()) return 1;
    kms.write("{\"device\": \"" + qEnvironmentVariable("BOOKIRO_GPU_DEVICE", "/dev/dri/renderD128").toUtf8() + "\", \"headless\": \"64x64\"}");
    kms.close();
    qputenv("QT_QPA_PLATFORM", "eglfs");
    qputenv("QT_QPA_EGLFS_INTEGRATION", "eglfs_kms");
    qputenv("QT_QPA_EGLFS_KMS_CONFIG", kms.fileName().toUtf8());
    qputenv("QT_QPA_EGLFS_DISABLE_INPUT", "1");
    qputenv("QT_QPA_EGLFS_HIDECURSOR", "1");
    qputenv("QT_QPA_ENABLE_TERMINAL_KEYBOARD", "1");
    qunsetenv("QT_QUICK_BACKEND");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
    QGuiApplication app(argc, argv);
    app.setApplicationName("bookiro-gpu");
    QQuickStyle::setStyle("Material");

    QCommandLineParser line;
    line.setApplicationDescription("Draws a QML file on the graphics chip, without a window.");
    line.addHelpOption();
    line.addPositionalArgument("file", "The .qml file. Its root is an Item.");
    line.addOptions({
        {"size", "Size in logical pixels.", "WxH", "1440x900"},
        {"dpr", "Device pixels per logical pixel.", "n", "2"},
        {"hz", "Frames per second of the clock.", "n", "120"},
        {"set", "Set a property of the root: name=JavaScript value. Repeatable.", "name=value"},
        {"do", "Run JavaScript in the root at a time: ms:code. Repeatable.", "ms:code"},
        {"mouse", "Mouse input at a time: ms:press|move|release:x:y. Repeatable.", "event"},
        {"shot", "Save a picture at these times.", "ms,ms"},
        {"crop", "Part of the picture to save, in device pixels.", "x,y,w,h"},
        {"strip", "Also put the pictures side by side, this many in a row.", "n"},
        {"scale", "Scale of each picture in the strip.", "n", "0.25"},
        {"out", "Where pictures go: a path without an ending.", "path", "/tmp/bookiro-gpu"},
        {"length", "How long to run, in ms.", "ms", "700"},
        {"repeat", "Run it all this many times, for timing.", "n", "1"},
        {"pace", "Wait for the time of each frame, as a screen would. Without it the chip runs flat out."},
        {"memory", "Print memory at these times.", "ms,ms"},
        {"frames", "Print every frame."},
        {"software", "Accept a software driver. Its times say nothing about a graphics chip."},
    });
    line.process(app);
    if (line.positionalArguments().size() != 1) line.showHelp(2);
    const auto wh = line.value("size").split('x');
    const QSize size(wh.value(0).toInt(), wh.value(1).toInt());
    const double dpr = line.value("dpr").toDouble(), step = 1000 / line.value("hz").toDouble();
    const QSize pixels = (QSizeF(size) * dpr).toSize();
    const auto times = [&](const char *name) {
        QList<double> out;
        for (const auto &t : line.value(name).split(',', Qt::SkipEmptyParts)) out << t.toDouble();
        return out;
    };

    QQuickRenderControl control;
    QQuickWindow window(&control);
    QQuickGraphicsConfiguration configuration;
    window.setGraphicsConfiguration(configuration);
    window.setGeometry(QRect(QPoint(), size));
    window.contentItem()->setSize(size);
    window.setColor(Qt::black);

    registerPlayback();
    QQmlEngine engine;
    engine.addImportPath("qrc:/");
    // Before anything has a window, which would bring a clock of its own.
    Clock clock;
    clock.install();
    // What Main.qml expects, for scenes that show the whole app. Its settings are
    // those of an empty home, see run.
    Translator translator(QDir::tempPath() + "/bookiro-gpu-language");
    Theme theme(qEnvironmentVariable("XDG_CONFIG_HOME"));
    Backend backend;
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    QObject::connect(&engine, &QQmlEngine::quit, &app, [] { ::exit(0); });
    QQmlComponent component(&engine, QUrl::fromLocalFile(QFileInfo(line.positionalArguments().first()).absoluteFilePath()));
    std::unique_ptr<QObject> made(component.create());
    auto *root = qobject_cast<QQuickItem *>(made.get());
    if (!root) { std::fprintf(stderr, "%s\n", qPrintable(component.errorString())); return 1; }
    root->setParentItem(window.contentItem());
    root->setSize(size);
    const auto run = [&](const QString &code) {
        QQmlExpression expression(qmlContext(root), root, code);
        const QVariant value = expression.evaluate();
        if (expression.hasError()) { std::fprintf(stderr, "%s\n", qPrintable(expression.error().toString())); ::exit(1); }
        return value;
    };
    for (const auto &set : line.values("set")) run(set.section('=', 0, 0) + " = (" + set.section('=', 1) + ")");

    if (!control.initialize()) qFatal("The graphics chip could not be started");
    QRhi *rhi = control.rhi();
    const auto driver = rhi->driverInfo();
    const bool cpu = driver.deviceType == QRhiDriverInfo::CpuDevice || driver.deviceName.contains("llvmpipe") || driver.deviceName.contains("softpipe");
    std::printf("API %s, device \"%s\"%s, %dx%d device pixels at dpr %g\n", rhi->backendName(), driver.deviceName.constData(),
        cpu ? " (SOFTWARE, not a graphics chip)" : "", pixels.width(), pixels.height(), dpr);
    if (cpu && !software) { std::fprintf(stderr, "Refusing a software driver. --software accepts it.\n"); return 3; }

    std::unique_ptr<QRhiTexture> color(rhi->newTexture(QRhiTexture::RGBA8, pixels, 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    std::unique_ptr<QRhiRenderBuffer> depth(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, pixels, 1));
    if (!color->create() || !depth->create()) qFatal("No texture to draw in");
    QRhiTextureRenderTargetDescription description{QRhiColorAttachment(color.get())};
    description.setDepthStencilBuffer(depth.get());
    std::unique_ptr<QRhiTextureRenderTarget> target(rhi->newTextureRenderTarget(description));
    std::unique_ptr<QRhiRenderPassDescriptor> pass(target->newCompatibleRenderPassDescriptor());
    target->setRenderPassDescriptor(pass.get());
    if (!target->create()) qFatal("No target to draw in");
    auto quick = QQuickRenderTarget::fromRhiRenderTarget(target.get());
    quick.setDevicePixelRatio(dpr);
    window.setRenderTarget(quick);

    // Between animations Qt goes by real time, and the next one would jump. So one
    // that nobody sees keeps the clock in charge.
    QPauseAnimation always(1000000000);
    always.start();
    bool dirty = true;
    QObject::connect(&control, &QQuickRenderControl::renderRequested, &app, [&] { dirty = true; });
    QObject::connect(&control, &QQuickRenderControl::sceneChanged, &app, [&] { dirty = true; });

    // The chip's own clock around everything a frame asks of it.
    constexpr quint32 TimeElapsed = 0x88BF;
    rhi->makeThreadLocalNativeContextCurrent();
    auto *context = QOpenGLContext::currentContext();
    const bool timed = context && context->hasExtension("GL_EXT_disjoint_timer_query");
    const auto beginQuery = reinterpret_cast<void (*)(quint32, quint32)>(context->getProcAddress("glBeginQueryEXT"));
    const auto endQuery = reinterpret_cast<void (*)(quint32)>(context->getProcAddress("glEndQueryEXT"));
    const auto result = reinterpret_cast<void (*)(quint32, quint32, quint64 *)>(context->getProcAddress("glGetQueryObjectui64vEXT"));
    quint32 query = 0;
    if (timed) reinterpret_cast<void (*)(int, quint32 *)>(context->getProcAddress("glGenQueriesEXT"))(1, &query);
    else std::printf("The driver has no timers: gpu times below are not measured\n");

    QList<Frame> frames;
    double gpuBusy = 0;
    const auto draw = [&](QImage *shot) {
        QRhiReadbackResult read;
        control.polishItems();
        control.beginFrame();
        rhi->makeThreadLocalNativeContextCurrent();
        if (timed) beginQuery(TimeElapsed, query);
        control.sync();
        control.render();
        if (shot) {
            auto *batch = rhi->nextResourceUpdateBatch();
            batch->readBackTexture({color.get()}, &read);
            control.commandBuffer()->resourceUpdate(batch);
        }
        control.endFrame(); // The commands go to the driver here.
        if (timed) endQuery(TimeElapsed);
        rhi->finish(); // Waits for the chip, so its work is in the wall time.
        if (timed) {
            quint64 ns = 0;
            result(query, 0x8866 /* GL_QUERY_RESULT */, &ns);
            gpuBusy = ns / 1e6;
        }
        if (shot) {
            *shot = QImage(reinterpret_cast<const uchar *>(read.data.constData()), read.pixelSize.width(), read.pixelSize.height(), QImage::Format_RGBA8888_Premultiplied).copy();
            if (rhi->isYUpInFramebuffer()) shot->flip();
        }
    };
    // Shaders, fonts and the first pages, which belong to opening and not to the motion.
    for (int i = 0; i < 12; ++i) {
        clock.step(step);
        app.processEvents();
        app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (dirty) { dirty = false; draw(nullptr); }
    }

    // A scene that has something to fetch first says when it is there.
    for (QElapsedTimer waited = [] { QElapsedTimer t; t.start(); return t; }(); root->property("waiting").toBool() && waited.elapsed() < 15000;) {
        clock.step(step);
        app.processEvents();
        if (dirty) { dirty = false; draw(nullptr); }
        QThread::msleep(2);
    }

    struct Event { double at; std::function<void()> act; };
    const double length = line.value("length").toDouble();
    const auto shots = times("shot"), memories = times("memory");
    QList<QImage> pictures;
    for (int go = 0; go < line.value("repeat").toInt(); ++go) {
        QList<Event> events;
        for (const auto &code : line.values("do"))
            events << Event{code.section(':', 0, 0).toDouble(), [&, js = code.section(':', 1)] { run(js); }};
        for (const auto &mouse : line.values("mouse")) {
            const auto part = mouse.split(':');
            events << Event{part.value(0).toDouble(), [&, part] {
                const QPointF at(part.value(2).toDouble(), part.value(3).toDouble());
                const bool press = part[1] == "press", release = part[1] == "release";
                QMouseEvent event(press ? QEvent::MouseButtonPress : release ? QEvent::MouseButtonRelease : QEvent::MouseMove, at, at, at,
                    press || release ? Qt::LeftButton : Qt::NoButton, release ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
                event.setTimestamp(quint64(clock.now));
                QCoreApplication::sendEvent(&window, &event);
            }};
        }
        std::stable_sort(events.begin(), events.end(), [](const Event &a, const Event &b) { return a.at < b.at; });
        QElapsedTimer wall;
        wall.start();
        bool first = true;
        int nextShot = 0, nextMemory = 0;
        for (int n = 0; n * step <= length + step / 2; ++n) {
            const double at = n * step;
            if (line.isSet("pace")) while (wall.nsecsElapsed() / 1e6 < at) QThread::usleep(50);
            QElapsedTimer timer;
            timer.start();
            const double began = threadMs();
            if (n) clock.step(step);
            while (!events.isEmpty() && events.first().at <= at + .01) events.takeFirst().act();
            app.processEvents();
            app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            const bool shoot = !go && nextShot < shots.size() && shots[nextShot] <= at + step / 2;
            if (dirty || shoot) {
                dirty = false;
                QImage picture;
                draw(shoot ? &picture : nullptr);
                // Reading a picture back costs time that no reader pays.
                if (!shoot) frames << Frame{at, threadMs() - began, timer.nsecsElapsed() / 1e6, gpuBusy, go, first};
                first = false;
                if (shoot) {
                    const auto crop = line.value("crop").split(',', Qt::SkipEmptyParts);
                    if (crop.size() == 4) picture = picture.copy(crop[0].toInt(), crop[1].toInt(), crop[2].toInt(), crop[3].toInt());
                    const QString path = QString("%1-%2.png").arg(line.value("out")).arg(int(shots[nextShot]), 4, 10, QChar('0'));
                    QDir().mkpath(QFileInfo(path).path());
                    if (!line.isSet("strip")) { picture.save(path); std::printf("%s\n", qPrintable(path)); }
                    pictures << picture;
                    ++nextShot;
                }
            }
            if (!go && nextMemory < memories.size() && memories[nextMemory] <= at + step / 2)
                std::printf("memory at %4.0f ms: %s\n", memories[nextMemory++], qPrintable(memory()));
        }
    }

    if (line.isSet("strip") && !pictures.isEmpty()) {
        const int columns = std::max(1, line.value("strip").toInt()), gap = 8;
        const QSize one = (QSizeF(pictures[0].size()) * line.value("scale").toDouble()).toSize();
        const int rows = (pictures.size() + columns - 1) / columns;
        QImage sheet(columns * (one.width() + gap) + gap, rows * (one.height() + gap) + gap, QImage::Format_RGB32);
        sheet.fill(QColor(110, 110, 110));
        QPainter painter(&sheet);
        for (int i = 0; i < pictures.size(); ++i)
            painter.drawImage(QPoint(gap + i % columns * (one.width() + gap), gap + i / columns * (one.height() + gap)),
                pictures[i].scaled(one, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
        painter.end();
        const QString path = line.value("out") + ".png";
        QDir().mkpath(QFileInfo(path).path());
        sheet.save(path);
        std::printf("%s\n", qPrintable(path));
    }
    if (line.isSet("frames"))
        for (const auto &f : frames) std::printf("%d %6.1f ms  cpu %.2f  gpu %.2f  wall %.2f%s\n", f.run, f.at, f.cpu, f.gpu, f.wall, f.first ? "  first" : "");
    for (const bool first : {true, false}) {
        QList<double> cpuTimes, gpuTimes, wallTimes;
        for (const auto &f : frames) if (f.first == first) { cpuTimes << f.cpu; gpuTimes << f.gpu; wallTimes << f.wall; }
        std::printf("%s frames: %lld\n  cpu   %s ms\n  gpu   %s ms\n  wall  %s ms (cpu, gpu and the wait between them)\n",
            first ? "first" : "later", (long long)wallTimes.size(), qPrintable(spread(cpuTimes)), qPrintable(spread(gpuTimes)), qPrintable(spread(wallTimes)));
    }
    if (!frames.isEmpty()) std::printf("last frame drawn at %.0f of %.0f ms\n", frames.last().at, length);

    made.reset();
    control.invalidate();
    return 0;
}
