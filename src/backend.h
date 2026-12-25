#pragma once
#include <QUrl>
#include <QProcess>
#include <QSettings>
#include <QVariantList>

class Backend : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.github.trollieske.Bookiro")
    Q_PROPERTY(QVariantList library READ library NOTIFY changed)
public:
    explicit Backend(QObject *parent = nullptr);
    ~Backend() override;
    QVariantList library() const { return rows; }
    Q_INVOKABLE void run(QString op, QString src, int page = 0);
    Q_INVOKABLE void stopTransfer();
    Q_INVOKABLE void remove(QString key);
    Q_INVOKABLE QVariant get(QString key, QVariant fallback) const;
    Q_INVOKABLE void save(QString key, QVariant value);
    Q_INVOKABLE QString fingerprint(QString name) const;
    Q_INVOKABLE QString path(QUrl url) const;
    Q_INVOKABLE QUrl local(QString name) const;
    Q_INVOKABLE void start();
    Q_INVOKABLE void configurePanel(QObject *object);
    Q_INVOKABLE void flush() { settings.sync(); }
public slots:
    Q_SCRIPTABLE void OpenFiles(const QStringList &paths);
signals:
    void activate(bool compact);
    void transferEnded();
    void changed();
    void result(QString op, QString src, QVariantMap data);
    void failed(QString reason, QString op);
private:
    void persist();
    void nextImport();
    void launch(QProcess *process);
    QSettings settings;
    QVariantList rows;
    QProcess *transfer = nullptr;
    QProcess *reader = nullptr;
    QList<QProcess *> imports;
    int importing = 0;
};
