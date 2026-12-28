#pragma once
#include <QColor>
#include <QPointer>
#include <QProcess>
#include <QQuickPaintedItem>
#include <QTimer>
#include <QUrl>
#include <QVariantList>

// Makes the types below available to QML as Bookiro.Playback.
void registerPlayback();

// How loud a file is, ten times a second from start to end. ffmpeg works it out
// at the lowest priority and the answer is kept in the cache, one byte per step,
// so twenty hours take 720 kB. Only files on this computer are analysed. For
// anything else, or a file ffmpeg can't read, it simply stays empty.
class Waveform : public QObject {
    Q_OBJECT
    Q_PROPERTY(QUrl source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    // Playback gets this many milliseconds to itself first.
    Q_PROPERTY(int patience MEMBER patience)
public:
    static constexpr int step = 100;
    explicit Waveform(QObject *parent = nullptr);
    ~Waveform() override;
    QUrl source() const { return url; }
    void setSource(const QUrl &source);
    bool ready() const { return !levels.isEmpty(); }
    bool busy() const { return wait.isActive() || process; }
    // The average level between two times, from 0 to 1.
    double level(double from, double to) const;
    qsizetype size() const { return levels.size(); }
    static QString cacheFile(const QString &path);
signals:
    void sourceChanged();
    void changed();
private:
    void analyse();
    void take();
    void finish(bool complete);
    void cancel();
    QUrl url;
    QString target;
    QByteArray levels, rest;
    QTimer wait;
    QPointer<QProcess> process;
    qsizetype shown = 0;
    int patience = 2500;
};

// The part of a waveform between two times, as a row of rounded bars. Without
// one it is a row of dots, which works as a plain line to seek along.
class WaveItem : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(Waveform *wave READ wave WRITE setWave NOTIFY changed)
    Q_PROPERTY(double from MEMBER from NOTIFY changed)
    Q_PROPERTY(double to MEMBER to NOTIFY changed)
    Q_PROPERTY(QColor color MEMBER color NOTIFY changed)
    Q_PROPERTY(double bar MEMBER bar NOTIFY changed)
    Q_PROPERTY(double gap MEMBER gap NOTIFY changed)
    // Times where a chapter begins. The row opens a little there.
    Q_PROPERTY(QVariantList breaks MEMBER breaks NOTIFY changed)
public:
    explicit WaveItem(QQuickItem *parent = nullptr);
    Waveform *wave() const { return source; }
    void setWave(Waveform *wave);
    void paint(QPainter *painter) override;
    int paints = 0;
signals:
    void changed();
private:
    QPointer<Waveform> source;
    double from = 0, to = 0, bar = 3, gap = 2;
    QColor color = Qt::white;
    QVariantList breaks;
};

// The book from the Bookiro mark without its three bars, in any color.
class MarkItem : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QColor color MEMBER color NOTIFY changed)
public:
    explicit MarkItem(QQuickItem *parent = nullptr);
    void paint(QPainter *painter) override;
signals:
    void changed();
private:
    QColor color = Qt::white;
};

// A quiet tone from a cover to put behind the player.
class CoverTint : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // The color most of a cover is made of.
    static QColor tone(const QImage &image);
    // The same for a picture file, read small on another thread. Answers with toned().
    Q_INVOKABLE void ask(const QUrl &file);
    // The ground colored by the cover, as far as the text on it allows.
    Q_INVOKABLE static QColor wash(const QVariant &image, const QColor &ground, const QColor &ink, const QColor &accent);
    static double contrast(const QColor &a, const QColor &b);
signals:
    void toned(const QUrl &file, const QColor &color);
};
