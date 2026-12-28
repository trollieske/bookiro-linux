#pragma once
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMutex>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>
#include <memory>
#include <sys/prctl.h>
#include <unistd.h>

// Ends with the test, also when the test crashes.
inline void bind(QProcess &process) {
    process.setChildProcessModifier([] { prctl(PR_SET_PDEATHSIG, SIGTERM); });
}

// A sound server of our own with one silent output, and what is heard there.
// Nothing reaches the speakers or the desktop's own sound server. Make it
// before the application, as Qt looks for the server only once.
class Ears {
public:
    // 20 ms of sound: when it came, how loud from 0 to 1, and its pitch in Hz.
    struct Moment { double at, loud, pitch; };

    static bool possible() {
        for (const char *tool : {"pipewire", "wireplumber", "pw-record", "pw-dump"})
            if (QStandardPaths::findExecutable(tool).isEmpty()) return false;
        return true;
    }
    Ears() {
        for (const char *part : {"/run", "/state", "/conf/pipewire/pipewire.conf.d"}) QDir().mkpath(dir.path() + part);
        QFile::setPermissions(dir.path() + "/run", QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QFile conf(dir.path() + "/conf/pipewire/pipewire.conf.d/ear.conf");
        if (conf.open(QIODevice::WriteOnly))
            conf.write("context.objects = [ { factory = adapter args = { factory.name = support.null-audio-sink node.name = ear "
                       "media.class = Audio/Sink object.linger = true audio.position = [ FL FR ] monitor.channel-volumes = true "
                       "priority.session = 2000 } } ]\n");
        conf.close();
        qputenv("XDG_RUNTIME_DIR", (dir.path() + "/run").toUtf8());
        for (const char *name : {"DBUS_SESSION_BUS_ADDRESS", "DBUS_SYSTEM_BUS_ADDRESS"}) qputenv(name, "unix:path=/dev/null");
        for (const char *name : {"PIPEWIRE_REMOTE", "PIPEWIRE_RUNTIME_DIR", "PULSE_SERVER", "PULSE_RUNTIME_PATH", "DISPLAY", "WAYLAND_DISPLAY"}) qunsetenv(name);
    }
    ~Ears() {
        done = true;
        if (listener) listener->wait();
        for (auto *process : {&manager, &server}) {
            process->terminate();
            if (!process->waitForFinished(2000)) process->kill();
            process->waitForFinished(1000);
        }
    }
    // Whether anything can be heard at all.
    bool open() {
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_CONFIG_HOME", dir.path() + "/conf");
        environment.insert("XDG_STATE_HOME", dir.path() + "/state");
        for (auto *process : {&server, &manager}) {
            bind(*process);
            process->setProcessEnvironment(environment);
            process->setStandardOutputFile(QProcess::nullDevice());
            process->setStandardErrorFile(QProcess::nullDevice());
        }
        server.start("pipewire", {});
        if (!server.waitForStarted() || !until([&] { return QFile::exists(dir.path() + "/run/pipewire-0"); }, 3000)) return false;
        manager.start("wireplumber", {});
        if (!manager.waitForStarted()) return false;
        clock.start();
        listener.reset(QThread::create([this] { listen(); }));
        listener->start();
        return until([&] { return moments() > 5; }, 8000);
    }
    // Whether anyone holds the way to the speakers open, silent or not.
    static bool held() {
        QProcess ask;
        ask.start("pw-dump", {});
        ask.waitForFinished(5000);
        return ask.readAllStandardOutput().contains("\"Stream/Output/Audio\"");
    }
    double now() const { return clock.nsecsElapsed() / 1e6; }
    qsizetype moments() const {
        const QMutexLocker guard(&lock);
        return heard.size();
    }
    QList<Moment> since(double start) const {
        const QMutexLocker guard(&lock);
        const auto first = std::lower_bound(heard.begin(), heard.end(), start, [](const Moment &m, double t) { return m.at < t; });
        return QList<Moment>(first, heard.end());
    }
    // The last time there was sound, in ms after start. -1 for none.
    double lastSound(double start, double least = 0.002) const {
        double last = -1;
        for (const auto &moment : since(start))
            if (moment.loud > least) last = moment.at - start;
        return last;
    }
    double loudness(double start) const {
        double sum = 0;
        const auto all = since(start);
        for (const auto &moment : all) sum += moment.loud * moment.loud;
        return all.isEmpty() ? 0 : std::sqrt(sum / all.size());
    }
    // The pitch most of the last while had, for a file that tells the time with it.
    double pitch(double start) const {
        QList<double> all;
        for (const auto &moment : since(start))
            if (moment.loud > 0.01) all << moment.pitch;
        std::sort(all.begin(), all.end());
        return all.isEmpty() ? 0 : all[all.size() / 2];
    }
    QString folder() const { return dir.path(); }

private:
    template <typename Check> static bool until(Check check, int ms) {
        QElapsedTimer spent;
        spent.start();
        while (!check()) {
            if (spent.elapsed() > ms) return false;
            QThread::msleep(20);
        }
        return true;
    }
    void listen() {
        constexpr int rate = 16000, frames = rate / 50;
        while (!done) {
            QProcess record;
            bind(record);
            record.start("pw-record", {"-P", "{ stream.capture.sink=true }", "--target", "ear", "--latency", "20ms", "--rate",
                                       QString::number(rate), "--channels", "1", "--format", "s16", "--raw", "-"});
            QByteArray sound;
            while (!done && record.state() != QProcess::NotRunning) {
                record.waitForReadyRead(100);
                sound += record.readAllStandardOutput();
                const double at = now();
                for (; sound.size() >= frames * 2; sound.remove(0, frames * 2)) {
                    double power = 0, across = 0, middle = 0;
                    double a = 0, b = 0;
                    for (int i = 0; i < frames; ++i) {
                        const double c = qFromLittleEndian<qint16>(sound.constData() + i * 2) / 32768.;
                        power += c * c;
                        if (i > 1) {
                            across += (a + c) * b;
                            middle += b * b;
                        }
                        a = b;
                        b = c;
                    }
                    // For a pure tone the samples beside each other tell the pitch.
                    const double pitch = middle > 0 ? std::acos(std::clamp(across / (2 * middle), -1., 1.)) * rate / (2 * M_PI) : 0;
                    const QMutexLocker guard(&lock);
                    // It comes in blocks of an eighth of a second, the last of it just now.
                    const double age = (sound.size() / 2 - frames) * 1000. / rate;
                    heard << Moment{std::max(at - age, heard.isEmpty() ? 0 : heard.last().at), std::sqrt(power / frames), pitch};
                }
            }
            record.kill();
            record.waitForFinished(1000);
            if (!done) QThread::msleep(100);
        }
    }
    QTemporaryDir dir;
    QProcess server, manager;
    QElapsedTimer clock;
    std::unique_ptr<QThread> listener;
    std::atomic_bool done = false;
    mutable QMutex lock;
    QList<Moment> heard;
};
