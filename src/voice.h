#pragma once
#include <QPointer>
#include <QQuickItem>
#include <QTimer>
#include <memory>

class QMediaPlayer;
struct VoiceTap;

// How the sound playing right now moves three bars: the low, middle and high
// part of the voice, each from 0 to 1. It listens to what the player sends to
// the speakers, and only while this item can actually be seen.
class Voice : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(QObject *player READ player WRITE setPlayer NOTIFY playerChanged)
    Q_PROPERTY(bool playing READ playing WRITE setPlaying NOTIFY playingChanged)
    Q_PROPERTY(bool live READ live NOTIFY liveChanged)
    Q_PROPERTY(double low READ low NOTIFY moved)
    Q_PROPERTY(double middle READ middle NOTIFY moved)
    Q_PROPERTY(double high READ high NOTIFY moved)
public:
    explicit Voice(QQuickItem *parent = nullptr);
    ~Voice() override;
    QObject *player() const { return source; }
    void setPlayer(QObject *player);
    bool playing() const { return on; }
    void setPlaying(bool playing);
    bool live() const { return clock.isActive(); }
    double low() const { return bars[0]; }
    double middle() const { return bars[1]; }
    double high() const { return bars[2]; }
    bool eventFilter(QObject *object, QEvent *event) override;
signals:
    void playerChanged();
    void playingChanged();
    void liveChanged();
    void moved();
protected:
    void itemChange(ItemChange change, const ItemChangeData &data) override;
private:
    void decide();
    void beat();
    QPointer<QObject> source;
    QPointer<QQuickWindow> stage;
    std::shared_ptr<VoiceTap> tap;
    QTimer clock;
    bool on = false;
    double bars[3] = {}, goal[3] = {}, peak[3] = {};
    quint64 heard = 0;
};
