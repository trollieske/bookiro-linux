#include "voice.h"
#include <QAudioBuffer>
#include <QEvent>
#include <QMediaPlayer>
#include <QMutex>
#include <QQuickWindow>
#include <algorithm>
#include <cmath>
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
#include <QAudioBufferOutput>
#endif

// One listener per player, shared by whoever shows it and gone with the last.
struct VoiceTap {
    explicit VoiceTap(QMediaPlayer *player);
    ~VoiceTap();
    static std::shared_ptr<VoiceTap> of(QMediaPlayer *player);
    // Filled on the player's audio thread and read from here.
    struct Sound {
        void hear(const QAudioBuffer &buffer);
        QMutex lock;
        double power[3] = {};
        quint64 serial = 0;
        double slow = 0, quick = 0;
    };
    std::shared_ptr<Sound> sound = std::make_shared<Sound>();
    QPointer<QMediaPlayer> player;
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QPointer<QAudioBufferOutput> output;
#endif
};

void VoiceTap::Sound::hear(const QAudioBuffer &buffer) {
    const QAudioFormat format = buffer.format();
    const int channels = format.channelCount(), size = format.bytesPerSample();
    if (!buffer.isValid() || channels < 1 || format.sampleRate() < 1) return;
    // Two gentle filters split the voice at 350 and 1800 Hz.
    const double a = 1 - std::exp(-2 * M_PI * 350 / format.sampleRate());
    const double b = 1 - std::exp(-2 * M_PI * 1800 / format.sampleRate());
    double sum[3] = {};
    const auto *data = buffer.constData<char>();
    const auto frames = buffer.frameCount();
    for (qsizetype i = 0; i < frames; ++i, data += channels * size) {
        // The first channel is enough. A voice is in the middle.
        const double sample = format.normalizedSampleValue(data);
        slow += a * (sample - slow);
        quick += b * (sample - quick);
        const double parts[3] = {slow, quick - slow, sample - quick};
        for (int p = 0; p < 3; ++p) sum[p] += parts[p] * parts[p];
    }
    if (!frames) return;
    const QMutexLocker guard(&lock);
    for (int p = 0; p < 3; ++p) power[p] = sum[p] / frames;
    ++serial;
}

VoiceTap::VoiceTap(QMediaPlayer *player) : player(player) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    output = new QAudioBufferOutput(player);
    // Straight on the audio thread, so the interface isn't woken for each buffer.
    QObject::connect(output, &QAudioBufferOutput::audioBufferReceived, output,
                     [sound = sound](const QAudioBuffer &buffer) { sound->hear(buffer); }, Qt::DirectConnection);
    player->setAudioBufferOutput(output);
#endif
}

VoiceTap::~VoiceTap() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (player && player->audioBufferOutput() == output) player->setAudioBufferOutput(nullptr);
    if (output) output->deleteLater();
#endif
}

std::shared_ptr<VoiceTap> VoiceTap::of(QMediaPlayer *player) {
    static std::weak_ptr<VoiceTap> current;
    auto tap = current.lock();
    if (!tap || tap->player != player) current = tap = std::make_shared<VoiceTap>(player);
    return tap;
}

Voice::Voice(QQuickItem *parent) : QQuickItem(parent) {
    // Twenty times a second is calm, and enough for bars this small.
    clock.setInterval(50);
    connect(&clock, &QTimer::timeout, this, &Voice::beat);
    connect(this, &QQuickItem::visibleChanged, this, &Voice::decide);
}

Voice::~Voice() {
    if (stage) stage->removeEventFilter(this);
}

void Voice::setPlayer(QObject *player) {
    if (player == source) return;
    source = player;
    tap.reset();
    decide();
    emit playerChanged();
}

void Voice::setPlaying(bool playing) {
    if (playing == on) return;
    on = playing;
    decide();
    emit playingChanged();
}

void Voice::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange) {
        if (stage) stage->removeEventFilter(this);
        stage = data.window;
        if (stage) stage->installEventFilter(this);
        QMetaObject::invokeMethod(this, &Voice::decide, Qt::QueuedConnection);
    }
    QQuickItem::itemChange(change, data);
}

// The window says when it is hidden, minimized, on another workspace or on a
// screen that is off: it is no longer exposed.
bool Voice::eventFilter(QObject *object, QEvent *event) {
    if (event->type() == QEvent::Expose || event->type() == QEvent::Hide || event->type() == QEvent::WindowStateChange)
        QMetaObject::invokeMethod(this, &Voice::decide, Qt::QueuedConnection);
    return QQuickItem::eventFilter(object, event);
}

void Voice::decide() {
    auto *media = qobject_cast<QMediaPlayer *>(source);
    const bool seen = isVisible() && stage && stage->isExposed() && !(stage->windowStates() & Qt::WindowMinimized);
    const bool run = on && media && seen;
    if (run == live()) return;
    if (run) {
        tap = VoiceTap::of(media);
        clock.start();
    } else {
        clock.stop();
        tap.reset();
        for (int p = 0; p < 3; ++p) bars[p] = goal[p] = 0;
        emit moved();
    }
    emit liveChanged();
}

void Voice::beat() {
    double power[3];
    {
        const QMutexLocker guard(&tap->sound->lock);
        std::copy_n(tap->sound->power, 3, power);
        if (tap->sound->serial != heard) {
            heard = tap->sound->serial;
            // Each part is measured against its own recent peak, which fades in
            // half a minute. Below -50 dB there is nothing to show.
            constexpr double least[3] = {1e-5, 1e-5, 1e-6};
            for (int p = 0; p < 3; ++p) {
                peak[p] = std::max({peak[p] * 0.998, power[p], least[p] * 8});
                goal[p] = power[p] < least[p] ? 0 : std::sqrt(power[p] / peak[p]);
            }
        }
    }
    bool changed = false;
    for (int p = 0; p < 3; ++p) {
        // Up with the syllable, down more slowly.
        const double next = bars[p] + (goal[p] - bars[p]) * (goal[p] > bars[p] ? 0.55 : 0.22);
        // Steps too small to see aren't worth a frame.
        const double rounded = goal[p] == 0 && next < 0.02 ? 0 : next;
        changed |= std::abs(rounded - bars[p]) > 0.004;
        if (std::abs(rounded - bars[p]) > 0.004) bars[p] = rounded;
    }
    if (changed) emit moved();
}
