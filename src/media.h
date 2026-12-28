#pragma once
#include <QCoreApplication>
#include <QDBusObjectPath>
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QElapsedTimer>
#include <QQuickWindow>

class MediaRoot : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")
    Q_PROPERTY(QString Identity READ identity CONSTANT)
    Q_PROPERTY(QString DesktopEntry READ desktop CONSTANT)
    Q_PROPERTY(bool CanRaise READ yes CONSTANT)
    Q_PROPERTY(bool CanQuit READ yes CONSTANT)
    Q_PROPERTY(bool HasTrackList READ no CONSTANT)
    Q_PROPERTY(QStringList SupportedUriSchemes READ none CONSTANT)
    Q_PROPERTY(QStringList SupportedMimeTypes READ none CONSTANT)
public:
    explicit MediaRoot(QQuickWindow *window) : QDBusAbstractAdaptor(window) {}
    QString identity() const { return "Bookiro"; }
    QString desktop() const { return "bookiro"; }
    bool yes() const { return true; }
    bool no() const { return false; }
    QStringList none() const { return {}; }
public slots:
    void Raise() { QMetaObject::invokeMethod(parent(),"raiseCurrent"); }
    void Quit() { QMetaObject::invokeMethod(parent(),"storePosition"); QCoreApplication::quit(); }
};

class Media : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2.Player")
    Q_PROPERTY(QString PlaybackStatus READ status)
    Q_PROPERTY(QVariantMap Metadata READ metadata)
    Q_PROPERTY(qlonglong Position READ position)
    Q_PROPERTY(bool CanControl READ yes)
    Q_PROPERTY(bool CanPlay READ loaded)
    Q_PROPERTY(bool CanPause READ loaded)
    Q_PROPERTY(bool CanSeek READ seekable)
    Q_PROPERTY(bool CanGoNext READ loaded)
    Q_PROPERTY(bool CanGoPrevious READ loaded)
    Q_PROPERTY(double Rate READ rate)
    Q_PROPERTY(double MinimumRate READ rate)
    Q_PROPERTY(double MaximumRate READ rate)
    Q_PROPERTY(double Volume READ volume)
public:
    explicit Media(QQuickWindow *window) : QDBusAbstractAdaptor(window) {
        connect(window, SIGNAL(playStateChanged()), this, SLOT(update()));
        connect(window, SIGNAL(mediaTitleChanged()), this, SLOT(update()));
        connect(window, SIGNAL(mediaDurationChanged()), this, SLOT(update()));
        connect(window, SIGNAL(mediaPositionChanged()), this, SLOT(moved()));
        clock.start();
    }
    QString status() const { return parent()->property("playState").toString(); }
    bool yes() const { return true; }
    bool loaded() const { return !parent()->property("mediaTitle").toString().isEmpty(); }
    bool seekable() const { return loaded() && length() > 0; }
    // The speed is chosen in the app, so the range is the current one.
    double rate() const {
        const auto *player = parent()->property("player").value<QObject *>();
        const double rate = player ? player->property("playbackRate").toDouble() : 0;
        return rate > 0 ? rate : 1;
    }
    double volume() const { return 1; }
    qlonglong length() const { return parent()->property("mediaDuration").toLongLong() * 1000; }
    qlonglong position() const { return parent()->property("mediaPosition").toLongLong() * 1000; }
    QVariantMap metadata() const {
        if (!loaded()) return {};
        return {{"xesam:title", parent()->property("mediaTitle")},
                {"mpris:length", length()},
                {"mpris:trackid", QVariant::fromValue(QDBusObjectPath("/bookiro/current"))}};
    }
signals:
    void Seeked(qlonglong Position);
public slots:
    void PlayPause() { QMetaObject::invokeMethod(parent(),"playPause"); }
    // While it waits for the network it isn't playing, but is asked to.
    void Play() { if (!parent()->property("going").toBool()) PlayPause(); }
    void Pause() { if (parent()->property("going").toBool()) PlayPause(); }
    void Stop() { Pause(); }
    void Previous() { Seek(-15000000); }
    void Next() { Seek(15000000); }
    void Seek(qlonglong delta) { SetPosition(QDBusObjectPath("/bookiro/current"),qBound(0LL,position()+delta,length())); }
    void SetPosition(const QDBusObjectPath &track, qlonglong pos) {
        if (seekable() && track.path() == "/bookiro/current" && pos >= 0 && pos <= length())
            QMetaObject::invokeMethod(parent(), "seekTo", Q_ARG(QVariant, QVariant(pos/1000)));
    }
private slots:
    // Clients count on from the last position they saw, so only a jump is told.
    void moved() {
        const auto now = position();
        if (now < last || now > last + clock.elapsed() * 1000 * rate() + 1500000) emit Seeked(now);
        last = now;
        clock.start();
    }
    void update() {
        auto signal = QDBusMessage::createSignal("/org/mpris/MediaPlayer2","org.freedesktop.DBus.Properties","PropertiesChanged");
        signal << QString("org.mpris.MediaPlayer2.Player")
               << QVariantMap{{"PlaybackStatus",status()},{"Metadata",metadata()},{"Rate",rate()},
                              {"MinimumRate",rate()},{"MaximumRate",rate()},
                              {"CanPlay",loaded()},{"CanPause",loaded()},{"CanSeek",seekable()},
                              {"CanGoNext",loaded()},{"CanGoPrevious",loaded()}} << QStringList{};
        QDBusConnection::sessionBus().send(signal);
    }
private:
    QElapsedTimer clock;
    qlonglong last = 0;
};
