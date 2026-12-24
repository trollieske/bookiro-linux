#include <QCursor>
#include <QScreen>
#include <QDateTime>
#include "backend.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

Backend::Backend(QObject *parent)
    : QObject(parent), settings("Bookiro", "Bookiro") {
    rows = QJsonDocument::fromJson(settings.value("library").toByteArray()).toVariant().toList();
}

Backend::~Backend() {
    for (auto *process : findChildren<QProcess *>()) {
        process->disconnect(this);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(1000);
        }
    }
}

void Backend::persist() {
    settings.setValue("library", QJsonDocument::fromVariant(rows).toJson(QJsonDocument::Compact));
    emit changed();
}

void Backend::remove(QString key) {
    rows.removeIf([&](const QVariant &item) { return item.toMap()["key"] == key; });
    persist();
}

QVariant Backend::get(QString key, QVariant fallback) const {
    return settings.value("state/" + QString::fromLatin1(key.toUtf8().toHex()), fallback);
}

void Backend::save(QString key, QVariant value) {
    settings.setValue("state/" + QString::fromLatin1(key.toUtf8().toHex()), value);
}

QString Backend::fingerprint(QString name) const {
    QFileInfo file(name);
    return name + ":" + QString::number(file.size()) + ":" + QString::number(file.lastModified().toMSecsSinceEpoch());
}

QString Backend::path(QUrl url) const { return url.toLocalFile(); }
QUrl Backend::local(QString name) const { return QUrl::fromLocalFile(name); }

void Backend::start() {
    if (qApp->applicationName() != "bookiro") return;
    OpenFiles(qApp->arguments().mid(1));
}

void Backend::OpenFiles(const QStringList &paths) {
    emit activate(paths.contains("--compact"));
    for (const auto &arg : paths) {
        if (arg.startsWith("--")) continue;
        const QFileInfo file(arg);
        if (file.exists() && (file.isFile() || file.isDir())) run("scan", file.absoluteFilePath());
    }
}

void Backend::stopTransfer() {
    if (transfer) {
        transfer->setProperty("cancel", true);
        transfer->kill();
    }
}

void Backend::run(QString op, QString src, int page) {
    if (src.isEmpty()) return;
    auto *process = new QProcess(this);
    if (op == "torrent") {
        if (transfer) {
            process->deleteLater();
            emit failed(tr("A transfer is already running"));
            return;
        }
        transfer = process;
    }
    if (op == "read") {
        if (reader) {
            reader->setProperty("cancel", true);
            reader->kill();
        }
        reader = process;
    }
    connect(process, &QProcess::readyReadStandardOutput, this, [=] {
        while (process->canReadLine()) {
            auto line = process->readLine();
            if (process->property("cancel").toBool()) continue;
            const auto data = QJsonDocument::fromJson(line).object().toVariantMap();
            if (data.isEmpty() || data.contains("error")) {
                emit failed(data.value("error", tr("Invalid media response")).toString());
                continue;
            }
            if (data.contains("rows")) {
                QSet<QString> keys;
                QVariantList incoming;
                for (const auto &row : data["rows"].toList()) {
                    const auto key = row.toMap()["key"].toString();
                    auto item = row.toMap();
                    const auto restored = item.take("restored").toMap();
                    for (auto it = restored.begin(); it != restored.end(); ++it)
                        save(it.key() + key, it.value());
                    if (!keys.contains(key)) incoming.append(item);
                    keys.insert(key);
                }
                rows.removeIf([&](const QVariant &v){ return keys.contains(v.toMap()["key"].toString()); });
                rows = incoming + rows;
                persist();
            }
            emit result(op, op == "remote" ? QString{} : src, data);
        }
    });
    connect(process, &QProcess::errorOccurred, this, [=](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            if (process == transfer) { transfer = nullptr; emit transferEnded(); }
            if (process == reader) reader = nullptr;
            emit failed(process->errorString());
            process->deleteLater();
        }
    });
    connect(process, &QProcess::finished, this, [=](int code) {
        if (process == transfer) { transfer = nullptr; emit transferEnded(); }
        if (process == reader) reader = nullptr;
        if (code && !process->property("cancel").toBool()) emit failed(tr("Media job failed"));
        process->deleteLater();
    });
    if (op != "torrent") QTimer::singleShot(150000, process, &QProcess::kill);
    QFile script(":/worker.py");
    if (!script.open(QIODevice::ReadOnly)) qFatal("Worker missing");
    const QJsonObject job{{"op",op},{"src",src},{"page",qMax(page,0)},
        {"cache",QStandardPaths::writableLocation(QStandardPaths::CacheLocation)},
        {"downloads",QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)+"/Bookiro"}};
    process->start("python3", {"-I", "-c", QString::fromUtf8(script.readAll())});
    process->write(QJsonDocument(job).toJson());
    process->closeWriteChannel();
}

#include <QWindow>
#include <QGuiApplication>
#ifdef BOOKIRO_LAYER_SHELL
#include <LayerShellQt/Window>
#endif

void Backend::configurePanel(QObject *object) {
    auto *window = qobject_cast<QWindow *>(object);
    if (!window) return;
    auto *screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    const QRect area = screen->availableGeometry();
    QSize size(qMin(484, area.width()-24), qMin(674, area.height()-64));
    window->resize(size);
#ifdef BOOKIRO_LAYER_SHELL
    if (QGuiApplication::platformName().startsWith("wayland")) {
        using Layer = LayerShellQt::Window;
        auto *layer = Layer::get(window);
        layer->setScope("bookiro-compact");
        layer->setLayer(Layer::LayerTop);
        layer->setAnchors(Layer::Anchors(Layer::AnchorTop) | Layer::AnchorRight);
        layer->setExclusiveZone(0);
        layer->setMargins(QMargins(0, 8, 10, 0));
        layer->setDesiredSize(size);
        layer->setKeyboardInteractivity(Layer::KeyboardInteractivityOnDemand);
        layer->setActivateOnShow(true);
        layer->setWantsToBeOnActiveScreen(true);
        return;
    }
#endif
    window->setPosition(area.right()-size.width()-10, area.top()+8);
}
