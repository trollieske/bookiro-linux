#pragma once
#include <QUrl>
#include <QProcess>
#include <QSettings>
#include <QVariantList>

class Backend : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.github.trollieske.Bookiro")
    Q_PROPERTY(QVariantList library READ library NOTIFY changed)
    // The jobs someone waits for, oldest first.
    Q_PROPERTY(QStringList working MEMBER working NOTIFY workingChanged)
public:
    explicit Backend(QObject *parent = nullptr);
    ~Backend() override;
    QVariantList library() const { return rows; }
    Q_INVOKABLE void run(QString op, QString src, int page = 0);
    Q_INVOKABLE void stopTransfer();
    // Ends what a server is asked for.
    Q_INVOKABLE void stop(const QString &op, const QString &id = {});
    Q_INVOKABLE void remove(QString key);
    // Out of the library, and back to where they were.
    Q_INVOKABLE QVariantList take(const QStringList &keys);
    Q_INVOKABLE void putBack(const QVariantList &taken);
    Q_INVOKABLE void rename(QString key, QString title, QString author);
    // New names and covers. Gives back what they were, to be described again.
    Q_INVOKABLE QVariantList describe(const QVariantList &changes);
    Q_INVOKABLE QVariant get(QString key, QVariant fallback) const;
    Q_INVOKABLE void save(QString key, QVariant value);
    Q_INVOKABLE QString fingerprint(QString name) const;
    Q_INVOKABLE QString path(QUrl url) const;
    Q_INVOKABLE QUrl local(QString name) const;
    Q_INVOKABLE bool exists(QUrl url) const;
    // Deletes a downloaded episode, and nothing that lies elsewhere.
    Q_INVOKABLE bool discard(QUrl url) const;
    Q_INVOKABLE void bring(const QStringList &paths);
    Q_INVOKABLE void start();
    Q_INVOKABLE void flush() { settings.sync(); }
    // Milliseconds a long job may be silent.
    int patience = 600000;
public slots:
    Q_SCRIPTABLE void OpenFiles(const QStringList &paths);
signals:
    void activate(bool compact);
    void transferEnded();
    void changed();
    void workingChanged();
    void result(QString op, QString src, QVariantMap data);
    void failed(QString reason, QString op, QString src = {});
private:
    void persist();
    int merge(const QString &op, QVariantList incoming);
    void settle(const QString &op);
    void nextImport();
    void launch(QProcess *process);
    QSettings settings;
    QVariantList rows;
    QStringList working;
    QProcess *transfer = nullptr;
    QProcess *reader = nullptr;
    QList<QProcess *> imports;
    int importing = 0;
};
