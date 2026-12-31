#include <QCursor>
#include <QScreen>
#include <QDateTime>
#include "backend.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>

namespace {

// A worker leads its own process group, so the tools it runs (ebook-convert,
// curl, ffmpeg) stop with it.
void signalWorker(QProcess *process, int signal) {
    if (const auto group = process->property("group").toInt(); group > 0) ::kill(-group, signal);
}

// Interrupted, a worker removes its temporary files. One that doesn't listen is killed.
void stopWorker(QProcess *process) {
    signalWorker(process, SIGINT);
    QTimer::singleShot(1500, process, [process] { signalWorker(process, SIGKILL); });
}

// These are about a server, whose password the job holds, so no one is told what it was. servers.py does them.
const QStringList serverJobs{"browse", "survey", "grab", "follow", "forget"};
// They take as long as they need, and only standing still ends them.
const QStringList tireless{"lookups", "torrent", "survey", "grab", "follow"};

} // namespace

Backend::Backend(QObject *parent)
    : QObject(parent), settings("Bookiro", "Bookiro") {
    rows = QJsonDocument::fromJson(settings.value("library").toByteArray()).toVariant().toList();
}

Backend::~Backend() {
    const auto processes = findChildren<QProcess *>();
    for (auto *process : processes) {
        process->disconnect(this);
        if (!process->property("finish").toBool()) signalWorker(process, SIGINT);
    }
    // Let the last position reach the sync folder before the app goes away.
    QDeadlineTimer sync(3000), others(1000);
    for (auto *process : processes) {
        const auto &deadline = process->property("finish").toBool() ? sync : others;
        if (process->state() != QProcess::NotRunning) process->waitForFinished(deadline.remainingTime());
        signalWorker(process, SIGKILL);
        if (process->state() != QProcess::NotRunning) process->waitForFinished(1000);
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

QVariantList Backend::take(const QStringList &keys) {
    const QSet<QString> gone(keys.begin(), keys.end());
    QVariantList taken, kept;
    for (int i = 0; i < rows.size(); ++i) {
        if (gone.contains(rows[i].toMap()["key"].toString())) taken.append(QVariantMap{{"at", i}, {"row", rows[i]}});
        else kept.append(rows[i]);
    }
    rows = kept;
    persist();
    return taken;
}

void Backend::putBack(const QVariantList &taken) {
    QSet<QString> present;
    for (const auto &row : std::as_const(rows)) present.insert(row.toMap()["key"].toString());
    for (const auto &item : taken) {
        const auto row = item.toMap()["row"].toMap();
        // It may have been imported again meanwhile.
        if (present.contains(row["key"].toString())) continue;
        rows.insert(qBound(0, item.toMap()["at"].toInt(), int(rows.size())), row);
    }
    persist();
}

void Backend::rename(QString key, QString title, QString author) {
    for (auto &item : rows) {
        auto row = item.toMap();
        if (row["key"] != key) continue;
        row["title"] = title;
        row["author"] = author;
        row["edited"] = true;
        item = row;
    }
    persist();
}

QVariantList Backend::describe(const QVariantList &changes) {
    QHash<QString, QVariantMap> wanted;
    for (const auto &item : changes) wanted.insert(item.toMap()["key"].toString(), item.toMap());
    QVariantList before;
    for (auto &item : rows) {
        auto row = item.toMap();
        const auto change = wanted.constFind(row["key"].toString());
        if (change == wanted.constEnd()) continue;
        QVariantMap old{{"key", row["key"]}};
        for (const char *field : {"title", "author", "cover", "edited", "picked"}) {
            if (!change->contains(field)) continue;
            old[field] = row[field];
            const auto value = change->value(field);
            // A mark that isn't set isn't there.
            if (value.isNull() || (value.typeId() == QMetaType::Bool && !value.toBool())) row.remove(field);
            else row[field] = value;
        }
        before.append(old);
        item = row;
    }
    persist();
    return before;
}

// What is known already stays where it is, and keeps what a new look at the
// file can't tell: names someone wrote, and a cover found elsewhere.
int Backend::merge(const QString &op, QVariantList incoming) {
    QHash<QString, int> places;
    for (int i = 0; i < rows.size(); ++i) places.insert(rows[i].toMap()["key"].toString(), i);
    QVariantList fresh;
    for (const auto &item : std::as_const(incoming)) {
        auto row = item.toMap();
        const auto place = places.constFind(row["key"].toString());
        if (place == places.constEnd()) {
            fresh.append(row);
            continue;
        }
        const auto old = rows[*place].toMap();
        const bool guessed = (op == "scan" || serverJobs.contains(op)) && row["title"] == QFileInfo(row["key"].toString()).completeBaseName();
        if (old["edited"].toBool() || guessed) {
            for (const char *field : {"title", "author", "edited"})
                if (old.contains(field)) row[field] = old[field];
        }
        // A cover someone chose, as long as it is still there.
        const bool picked = old["picked"].toBool() && QFileInfo::exists(QUrl(old["cover"].toString()).toLocalFile());
        if (picked) row["picked"] = true;
        if ((picked || row["cover"].toString().isEmpty()) && old.contains("cover")) row["cover"] = old["cover"];
        rows[*place] = row;
    }
    rows = fresh + rows;
    persist();
    return fresh.size();
}

void Backend::settle(const QString &op) {
    if (working.removeOne(op)) emit workingChanged();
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
bool Backend::exists(QUrl url) const { return QFileInfo::exists(url.toLocalFile()); }

bool Backend::discard(QUrl url) const {
    const QFileInfo file(url.toLocalFile());
    const auto ours = QFileInfo(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/Bookiro/Podcasts").canonicalFilePath();
    return !ours.isEmpty() && file.isFile() && !file.isSymLink() && file.canonicalPath() == ours && QFile::remove(file.filePath());
}

void Backend::start() {
    if (qApp->applicationName() != "bookiro") return;
    OpenFiles(qApp->arguments().mid(1));
}

void Backend::OpenFiles(const QStringList &paths) {
    emit activate(paths.contains("--compact"));
    QStringList media;
    for (const auto &arg : paths) {
        if (arg.startsWith("--")) continue;
        const QFileInfo file(arg);
        if (file.exists() && (file.isFile() || file.isDir())) media << file.absoluteFilePath();
    }
    bring(media);
}

// Files and folders for the library. Several are one job, with a list for a path.
void Backend::bring(const QStringList &paths) {
    if (paths.size() == 1) run("scan", paths.first());
    else if (!paths.isEmpty()) run("scan", QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(paths)).toJson(QJsonDocument::Compact)));
}

// The number of a job about a server, or what another one is about. Without it, all of that kind.
void Backend::stop(const QString &op, const QString &id) {
    for (auto *process : findChildren<QProcess *>()) {
        if (process->property("op") != op || (!id.isEmpty() && process->property("id") != id)) continue;
        process->setProperty("cancel", true);
        stopWorker(process);
    }
}

void Backend::stopTransfer() {
    if (transfer) {
        transfer->setProperty("cancel", true);
        signalWorker(transfer, SIGKILL);
    }
}

// Dropping a thousand files asks for a thousand imports.
void Backend::nextImport() {
    while (importing < 4 && !imports.isEmpty()) {
        ++importing;
        launch(imports.takeFirst());
    }
}

void Backend::run(QString op, QString src, int page) {
    if (src.isEmpty()) return;
    auto *process = new QProcess(this);
    process->setProperty("finish", op == "sync");
    const bool queued = op == "scan" || op == "feed";
    if (op == "torrent") {
        if (transfer) {
            process->deleteLater();
            emit failed(tr("A transfer is already running"), op);
            return;
        }
        transfer = process;
    }
    if (op == "browse") stop(op);  // Only the last folder is waited for.
    const bool onServer = serverJobs.contains(op);
    // Its number is enough to know it by.
    const auto told = onServer ? QString::number(QJsonDocument::fromJson(src.toUtf8()).object()["id"].toInt()) : op == "sync" ? QString{} : src;
    process->setProperty("id", told);
    if (op == "read") {
        if (reader) {
            reader->setProperty("cancel", true);
            stopWorker(reader);
        }
        reader = process;
    }
    connect(process, &QProcess::readyReadStandardOutput, this, [=] {
        // These take hours, so only standing still ends them.
        if (auto *limit = process->findChild<QTimer *>("limit"); limit && tireless.contains(op)) limit->start();
        while (process->canReadLine()) {
            auto line = process->readLine();
            if (process->property("cancel").toBool()) continue;
            auto data = QJsonDocument::fromJson(line).object().toVariantMap();
            if (data.isEmpty() || data.contains("error")) {
                emit failed(data.value("error", tr("Invalid media response")).toString(), op, told);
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
                data["added"] = merge(op, incoming);
            }
            emit result(op, told, data);
        }
    });
    connect(process, &QProcess::errorOccurred, this, [=](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            if (process == transfer) { transfer = nullptr; emit transferEnded(); }
            if (process == reader) reader = nullptr;
            if (queued) { --importing; nextImport(); }
            emit failed(process->errorString(), op, told);
            settle(op);
            process->deleteLater();
        }
    });
    connect(process, &QProcess::finished, this, [=](int code) {
        signalWorker(process, SIGKILL);
        if (queued) { --importing; nextImport(); }
        if (process == transfer) { transfer = nullptr; emit transferEnded(); }
        if (process == reader) reader = nullptr;
        if (code && !process->property("cancel").toBool()) emit failed(tr("Media job failed"), op, told);
        settle(op);
        process->deleteLater();
    });
    if (!QStringList{"read", "sync", "chapters", "torrent", "services", "browse", "survey", "follow", "forget", "grab", "offline"}.contains(op)) {
        working.append(op);
        emit workingChanged();
    }
    QFile script(":/worker.py");
    if (!script.open(QIODevice::ReadOnly)) qFatal("Worker missing");
    const QJsonObject job{{"op",op},{"src",src},{"page",qMax(page,0)},
        {"cache",QStandardPaths::writableLocation(QStandardPaths::CacheLocation)},
        {"downloads",QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)+"/Bookiro"}};
    process->setProgram("python3");
    QStringList arguments{"-I", "-c", QString::fromUtf8(script.readAll())};
    if (onServer || op == "sync") {
        QFile more(":/servers.py");
        if (!more.open(QIODevice::ReadOnly)) qFatal("Worker missing");
        arguments << QString::fromUtf8(more.readAll());
    }
    process->setArguments(arguments);
    process->setProperty("job", QJsonDocument(job).toJson());
    process->setProperty("op", op);
    process->setChildProcessModifier([] {
        ::setpgid(0, 0);
        ::prctl(PR_SET_PDEATHSIG, SIGINT);
        ::signal(SIGINT, SIG_DFL);
    });
    if (queued) {
        imports.append(process);
        nextImport();
    } else {
        launch(process);
    }
}

void Backend::launch(QProcess *process) {
    process->start();
    // Set on both sides, so it holds whichever runs first.
    if (const auto pid = process->processId()) ::setpgid(pid, pid);
    process->setProperty("group", process->processId());
    process->write(process->property("job").toByteArray());
    process->closeWriteChannel();
    const auto op = process->property("op").toString();
    // Copying or reading a large library takes its time. Everything else is quick or stuck.
    const bool slow = QStringList{"scan", "backup", "restore", "offline", "acquire"}.contains(op);
    const auto end = [process](int after) {
        auto *limit = new QTimer(process);
        limit->setSingleShot(true);
        connect(limit, &QTimer::timeout, process, [process] { stopWorker(process); });
        limit->start(after);
        return limit;
    };
    end(slow ? 3600000 : tireless.contains(op) ? patience : 150000)->setObjectName("limit");
    // The worker ends a torrent after a day. This is for one that doesn't.
    if (op == "torrent") end(25 * 3600000);
}
