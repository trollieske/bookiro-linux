#include "waveform.h"
#include "panel.h"
#include "hands.h"
#include "paginator.h"
#include "voice.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QPainter>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThreadPool>
#include <QtQml>
#include <algorithm>
#include <array>
#include <cmath>
#include <csignal>
#include <cstring>
#include <vector>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

namespace {

const QByteArray magic = "BKWAVE1\n";
// A hundred hours. Beyond that the rest of the file stays a line of dots.
constexpr qsizetype most = 3600000;
constexpr int kept = 200;

} // namespace

void registerPlayback() {
    qmlRegisterType<Waveform>("Bookiro.Playback", 1, 0, "Waveform");
    qmlRegisterType<WaveItem>("Bookiro.Playback", 1, 0, "WaveItem");
    qmlRegisterType<MarkItem>("Bookiro.Playback", 1, 0, "MarkItem");
    qmlRegisterType<CoverTint>("Bookiro.Playback", 1, 0, "CoverTint");
    qmlRegisterType<Voice>("Bookiro.Playback", 1, 0, "Voice");
    qmlRegisterType<Paginator>("Bookiro.Playback", 1, 0, "Paginator");
    qmlRegisterType<Hands>("Bookiro.Playback", 1, 0, "Hands");
    qmlRegisterType<Panel>("Bookiro.Playback", 1, 0, "Panel");
    qmlRegisterType<EnterKey>("Bookiro.Playback", 1, 0, "EnterKey");
}

Waveform::Waveform(QObject *parent) : QObject(parent) {
    wait.setSingleShot(true);
    connect(&wait, &QTimer::timeout, this, &Waveform::analyse);
}

Waveform::~Waveform() { cancel(); }

QString Waveform::cacheFile(const QString &path) {
    const QFileInfo file(path);
    const QString identity = file.absoluteFilePath() + '\n' + QString::number(file.size()) + '\n'
        + QString::number(file.lastModified().toMSecsSinceEpoch());
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/waves/"
        + QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex().left(32)) + ".wave";
}

void Waveform::cancel() {
    wait.stop();
    if (!process) return;
    // Alone in its process group, and it has written nothing but the pipe.
    process->disconnect(this);
    if (process->processId() > 0) ::kill(process->processId(), SIGKILL);
    process->waitForFinished(1000);
    delete process;
}

void Waveform::setSource(const QUrl &source) {
    if (source == url) return;
    cancel();
    url = source;
    levels.clear();
    rest.clear();
    shown = 0;
    target.clear();
    const QString path = url.toLocalFile();
    if (!path.isEmpty() && QFileInfo(path).isFile()) {
        target = cacheFile(path);
        QFile file(target);
        if (file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly) && file.size() <= most + magic.size() && file.read(magic.size()) == magic) {
            levels = file.readAll();
            // Read again, so it is among the last to be cleared out.
            file.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
        } else {
            wait.start(patience);
        }
    }
    emit sourceChanged();
    emit changed();
}

void Waveform::analyse() {
    process = new QProcess(this);
    process->setProgram("ffmpeg");
    // One channel, squared and averaged by the resampler. That leaves 80 bytes
    // for each second of sound, so nothing heavy ever reaches this process.
    process->setArguments({"-nostdin", "-v", "error", "-protocol_whitelist", "file", "-threads", "1",
        "-i", "file:" + url.toLocalFile(), "-filter_complex_threads", "1", "-filter_complex",
        "[0:a:0]aformat=sample_fmts=fltp:channel_layouts=mono,aresample=8000,asplit[a][b];"
        "[a][b]amultiply,aresample=20:filter_size=4[o]",
        "-map", "[o]", "-f", "f32le", "-"});
    process->setStandardErrorFile(QProcess::nullDevice());
    process->setChildProcessModifier([] {
        ::setpgid(0, 0);
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
        ::setpriority(PRIO_PROCESS, 0, 19);
        const sched_param none{};
        ::sched_setscheduler(0, SCHED_IDLE, &none);
    });
    connect(process, &QProcess::readyReadStandardOutput, this, &Waveform::take);
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(false);
    });
    connect(process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        take();
        finish(code == 0 && status == QProcess::NormalExit);
    });
    process->start(QIODevice::ReadOnly);
}

void Waveform::take() {
    rest += process->readAllStandardOutput();
    // Two mean squares make one step.
    constexpr qsizetype pair = 2 * sizeof(float);
    const qsizetype pairs = rest.size() / pair;
    for (qsizetype i = 0; i < pairs && levels.size() < most; ++i) {
        float power[2];
        std::memcpy(power, rest.constData() + i * pair, pair);
        const double mean = (std::max(0.f, power[0]) + std::max(0.f, power[1])) / 2;
        // The fourth root keeps quiet voices apart in eight bits.
        levels.append(char(uchar(std::lround(255 * std::min(1.0, std::sqrt(std::sqrt(mean)))))));
    }
    rest.remove(0, pairs * pair);
    if (levels.size() >= most) {
        process->disconnect(this);
        ::kill(process->processId(), SIGKILL);
        finish(true);
        return;
    }
    // Long files grow into view, a good stretch at a time.
    if (levels.size() - shown > std::max<qsizetype>(6000, shown / 6)) {
        shown = levels.size();
        emit changed();
    }
}

void Waveform::finish(bool complete) {
    if (process) process->deleteLater();
    process = nullptr;
    // What there is of a damaged file is still true, so it stays on screen.
    if (complete && !levels.isEmpty()) {
        const QDir folder = QFileInfo(target).dir();
        folder.mkpath(".");
        QSaveFile file(target);
        if (file.open(QIODevice::WriteOnly)) {
            file.write(magic + levels);
            file.commit();
        }
        const auto files = folder.entryInfoList({"*.wave"}, QDir::Files, QDir::Time);
        for (qsizetype i = kept; i < files.size(); ++i) QFile::remove(files[i].filePath());
    }
    emit changed();
}

double Waveform::level(double from, double to) const {
    const auto first = qsizetype(std::max(0.0, from / step));
    const auto last = std::min<qsizetype>(levels.size(), std::max<qsizetype>(first + 1, std::ceil(to / step)));
    double sum = 0;
    for (auto i = first; i < last; ++i) {
        const double root = uchar(levels[i]) / 255.0;
        sum += root * root;
    }
    return last > first ? sum / (last - first) : 0;
}

WaveItem::WaveItem(QQuickItem *parent) : QQuickPaintedItem(parent) {
    connect(this, &WaveItem::changed, this, [this] { update(); });
}

void WaveItem::setWave(Waveform *wave) {
    if (wave == source) return;
    if (source) source->disconnect(this);
    source = wave;
    if (source) connect(source, &Waveform::changed, this, [this] { update(); });
    emit changed();
}

void WaveItem::paint(QPainter *painter) {
    ++paints;
    const double span = to - from;
    const int count = int((width() + gap) / (bar + gap));
    if (count < 1) return;
    std::vector<double> heights(count);
    double top = 0;
    if (source && source->ready() && span > 0) {
        for (int i = 0; i < count; ++i) {
            const double x = i * (bar + gap);
            heights[i] = source->level(from + span * x / width(), from + span * (x + bar + gap) / width());
            top = std::max(top, heights[i]);
        }
    }
    std::vector<double> ticks;
    for (const auto &value : std::as_const(breaks)) {
        const double at = value.toDouble();
        if (span > 0 && at > from && at < to) ticks.push_back((at - from) / span * width());
    }
    // Too many to tell apart say nothing.
    if (ticks.size() * 9 > width()) ticks.clear();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(color);
    for (int i = 0; i < count; ++i) {
        const double x = i * (bar + gap);
        const auto near = std::lower_bound(ticks.begin(), ticks.end(), x - 2);
        if (near != ticks.end() && *near <= x + bar + 2) continue;
        // Relative to the loudest bar in view, so a quiet recording shows too.
        // The power sets pauses apart from speech and leaves silence at zero.
        const double share = top > 0.002 ? std::pow(heights[i] / top, 1.5) : 0;
        const double tall = std::max(bar, share * height());
        painter->drawRoundedRect(QRectF(x, (height() - tall) / 2, bar, tall), bar / 2, bar / 2);
    }
    for (const double x : ticks) painter->drawRect(QRectF(std::round(x - 0.5), height() * 0.1, 1, height() * 0.8));
}

MarkItem::MarkItem(QQuickItem *parent) : QQuickPaintedItem(parent) {
    connect(this, &MarkItem::changed, this, [this] { update(); });
}

void MarkItem::paint(QPainter *painter) {
    const QSize size = (QSizeF(width(), height()) * painter->device()->devicePixelRatioF()).toSize();
    if (size.isEmpty()) return;
    static const QImage mark = [] {
        // Everything outside the book is empty, and the bars are drawn live.
        QImage image = QImage(":/mark.png").convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QPainter eraser(&image);
        eraser.setCompositionMode(QPainter::CompositionMode_Clear);
        eraser.fillRect(QRect(216, 204, 82, 114), Qt::transparent);
        eraser.end();
        return image;
    }();
    QImage tinted = mark.copy(140, 130, 240, 244).scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QPainter tint(&tinted);
    tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
    tint.fillRect(tinted.rect(), color);
    tint.end();
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(QRectF(0, 0, width(), height()), tinted);
}

double CoverTint::contrast(const QColor &a, const QColor &b) {
    const auto luminance = [](const QColor &c) {
        const auto part = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * part(c.redF()) + 0.7152 * part(c.greenF()) + 0.0722 * part(c.blueF());
    };
    const double x = luminance(a) + 0.05, y = luminance(b) + 0.05;
    return x > y ? x / y : y / x;
}

void CoverTint::ask(const QUrl &file) {
    if (!file.isLocalFile()) return;
    QThreadPool::globalInstance()->start([self = QPointer<CoverTint>(this), file] {
        QImageReader reader(file.toLocalFile());
        // JPEG is far cheaper to read at an eighth of its size.
        if (reader.size().isValid()) reader.setScaledSize(reader.size().scaled(48, 48, Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
        const QImage image = reader.read();
        QColor color;
        if (!image.isNull()) {
            // Halfway to what the cover is on the whole: a black one with gold
            // letters is bound in black.
            const QColor tint = tone(image), all = image.scaled(1, 1, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).pixelColor(0, 0);
            color = QColor::fromRgbF((tint.redF() + all.redF()) / 2, (tint.greenF() + all.greenF()) / 2, (tint.blueF() + all.blueF()) / 2);
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, file, color] {
            if (self && color.isValid()) emit self->toned(file, color);
        });
    });
}

QColor CoverTint::tone(const QImage &picture) {
    const QImage image = picture.scaled(24, 24).convertToFormat(QImage::Format_RGB32);
    // The hue that colors most of the cover, and what it looks like there.
    struct Hue { double weight = 0, r = 0, g = 0, b = 0; };
    std::array<Hue, 12> hues;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor c = image.pixelColor(x, y);
            const double weight = c.hsvSaturationF() * c.valueF() + 0.001;
            auto &hue = hues[std::max(0, c.hsvHue()) / 30 % 12];
            hue.weight += weight;
            hue.r += weight * c.redF();
            hue.g += weight * c.greenF();
            hue.b += weight * c.blueF();
        }
    }
    const Hue &most = *std::max_element(hues.begin(), hues.end(), [](const Hue &a, const Hue &b) { return a.weight < b.weight; });
    if (most.weight <= 0) return {};
    return QColor::fromRgbF(most.r / most.weight, most.g / most.weight, most.b / most.weight);
}

QColor CoverTint::wash(const QVariant &picture, const QColor &ground, const QColor &ink, const QColor &accent) {
    if (picture.value<QImage>().isNull()) return ground;
    const QColor tone = CoverTint::tone(picture.value<QImage>());
    const auto mix = [](const QColor &a, const QColor &b, double share) {
        return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * share, a.greenF() + (b.greenF() - a.greenF()) * share,
                                a.blueF() + (b.blueF() - a.blueF()) * share);
    };
    // Text has to stay as readable as it needs to be. A theme that starts out
    // below that keeps nearly all it had.
    const auto reads = [&](const QColor &back, const QColor &front, const QColor &plain, double need) {
        return contrast(back, front) >= std::min(need, contrast(ground, plain) * 0.95);
    };
    for (double share = 0.45; share > 0.02; share -= 0.03) {
        const QColor back = mix(ground, tone, share);
        if (reads(back, ink, ink, 7) && reads(back, mix(back, ink, 0.68), mix(ground, ink, 0.68), 4.5) && reads(back, accent, accent, 4.5))
            return back;
    }
    return ground;
}
