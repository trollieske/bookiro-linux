#pragma once
#include <QCoreApplication>
#include <QDBusObjectPath>
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QQuickWindow>

class MediaRoot : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")
    Q_PROPERTY(QString Identity READ identity CONSTANT)
    Q_PROPERTY(QString DesktopEntry READ desktop CONSTANT)
    Q_PROPERTY(bool CanRaise READ yes CONSTANT)
    Q_PROPERTY(bool CanQuit READ yes CONSTANT)
    Q_PROPERTY(bool HasTrackList READ no CONSTANT)
public:
    explicit MediaRoot(QQuickWindow *window) : QDBusAbstractAdaptor(window) {}
    QString identity() const { return "Bookiro"; }
    QString desktop() const { return "bookiro"; }
    bool yes() const { return true; }
    bool no() const { return false; }
public slots:
    void Raise() { QMetaObject::invokeMethod(parent(),"present",Q_ARG(QVariant,QVariant(false))); }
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
    Q_PROPERTY(bool CanSeek READ loaded)
    Q_PROPERTY(bool CanGoNext READ loaded)
    Q_PROPERTY(bool CanGoPrevious READ loaded)
public:
    explicit Media(QQuickWindow *window) : QDBusAbstractAdaptor(window) {
        connect(window, SIGNAL(playStateChanged()), this, SLOT(update()));
        connect(window, SIGNAL(mediaTitleChanged()), this, SLOT(update()));
        connect(window, SIGNAL(mediaDurationChanged()), this, SLOT(update()));
    }
    QString status() const { return parent()->property("playState").toString(); }
    bool yes() const { return true; }
    bool loaded() const { return !parent()->property("mediaTitle").toString().isEmpty(); }
    qlonglong position() const { return parent()->property("mediaPosition").toLongLong() * 1000; }
    QVariantMap metadata() const {
        if (!loaded()) return {};
        return {{"xesam:title", parent()->property("mediaTitle")},
                {"mpris:length", parent()->property("mediaDuration").toLongLong()*1000},
                {"mpris:trackid", QVariant::fromValue(QDBusObjectPath("/bookiro/current"))}};
    }
public slots:
    void PlayPause() { QMetaObject::invokeMethod(parent(),"toggle"); }
    void Play() { if (status() != "Playing") PlayPause(); }
    void Pause() { if (status() == "Playing") PlayPause(); }
    void Stop() { Pause(); }
    void Previous() { Seek(-15000000); }
    void Next() { Seek(15000000); }
    void Seek(qlonglong delta) { SetPosition(QDBusObjectPath("/bookiro/current"),position()+delta); }
    void SetPosition(const QDBusObjectPath &track, qlonglong pos) {
        if (track.path() == "/bookiro/current")
            QMetaObject::invokeMethod(parent(), "seekTo", Q_ARG(QVariant, QVariant(pos/1000)));
    }
private slots:
    void update() {
        auto signal = QDBusMessage::createSignal("/org/mpris/MediaPlayer2","org.freedesktop.DBus.Properties","PropertiesChanged");
        signal << QString("org.mpris.MediaPlayer2.Player")
               << QVariantMap{{"PlaybackStatus",status()},{"Metadata",metadata()}} << QStringList{};
        QDBusConnection::sessionBus().send(signal);
    }
};
