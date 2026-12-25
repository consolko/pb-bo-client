#include "registry_storage.h"
#include "book_file.h"
#include "download_record.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace RegistryStorage {
bool validId(const QString &id) {
    static const QRegularExpression pattern("^[1-9][0-9]*$");
    bool ok = false;
    const auto number = id.toLongLong(&ok);
    return pattern.match(id).hasMatch() && ok && number <= 2147483647;
}

bool storagePath(const QString &path) {
    if (path != QDir::cleanPath(path) || path.contains(QChar::Null)) return false;
    const auto root = storageRoot();
    if (path == root) return true;
    if (!path.startsWith(root + '/')) return false;
    const auto parts = path.mid(root.size() + 1).split('/');
    if (parts.first() == "system" || parts.first() == "applications") return false;
    for (const auto &part : parts) if (part.startsWith('.')) return false;
    return true;
}

QString recordPath(const QString &scope, const QString &id, const QJsonObject &record) {
    static const QRegularExpression versioned("^[1-9][0-9]*-[0-9a-f-]{36}\\.[a-z0-9]+$");
    static const QRegularExpression sha256("^[0-9a-f]{64}$");
    const QString format = fileFormat(QJsonObject{{"format", record["format"].toString("epub")}});
    const QString name = record["filename"].toString(id + ".epub");
    const auto bytes = record["bytes"];
    if (format.isEmpty() || !name.endsWith("." + format) || !validId(id) || record["fileId"].toInt() != id.toInt() ||
        !sha256.match(record["sha256"].toString()).hasMatch() ||
        !bytes.isDouble() || bytes.toDouble() < 0 || bytes.toDouble() > maxBook ||
        bytes.toDouble() != qint64(bytes.toDouble()) ||
        (name != id + ".epub" && (!versioned.match(name).hasMatch() || !name.startsWith(id + "-"))) ||
        QFileInfo(name).fileName() != name) return {};
    const QString directory = record["directory"].toString();
    if (!directory.isEmpty() && !storagePath(directory)) return {};
    return (directory.isEmpty() ? scope : directory) + "/" + name;
}

QString availableRecord(const QString &scope, const QString &id, const QJsonObject &record) {
    const auto path = recordPath(scope, id, record);
    const QFileInfo info(path);
    return !record["invalid"].toBool() && !path.isEmpty() && info.canonicalPath() == info.absolutePath() &&
           info.isFile() && !info.isSymLink() && info.size() == record["bytes"].toDouble() ? path : QString{};
}

namespace {
bool readRecords(const QString &scope, Snapshot &snapshot, const FileCancellation &cancel) {
    const auto directory = scope + "/records";
    if (!QDir().mkpath(directory)) return false;
    const QFileInfo info(directory);
    if (!info.isDir() || !info.isReadable() || info.canonicalFilePath() != directory) return false;
    bool readable = true;
    for (const auto &name : QDir(directory).entryList({"*.json"}, QDir::AllEntries | QDir::NoDotAndDotDot)) {
        if (fileCancelled(cancel)) return false;
        const auto id = name.chopped(5);
        if (!validId(id)) continue;
        const auto path = directory + "/" + name;
        const auto stamp = fileStamp(path);
        if (!stamp.valid) {
            readable = false;
            continue;
        }
        const auto record = readObject(path);
        if (recordPath(scope, id, record).isEmpty()) {
            readable = false;
            continue;
        }
        snapshot.records[id] = record;
        if (fileStamp(path) == stamp) snapshot.stamps[id] = stamp;
        else readable = false;
    }
    return readable;
}

bool migrate(const QString &scope, Snapshot &snapshot, const FileCancellation &cancel) {
    const auto oldPath = scope + "/downloads.json";
    if (QFileInfo(oldPath).isSymLink()) return false;
    if (!QFile::exists(oldPath)) return true;
    const auto oldStamp = fileStamp(oldPath);
    if (!oldStamp.valid || oldStamp.bytes > maxJson) return false;
    QFile legacy(oldPath);
    if (!legacy.open(QIODevice::ReadOnly)) return false;
    const auto document = QJsonDocument::fromJson(legacy.readAll());
    if (!document.isObject() || fileStamp(oldPath) != oldStamp) return false;
    legacy.close();
    const auto records = document.object();
    const auto items = records.isEmpty() ? QJsonArray{} : readObject(scope + "/catalog.json")["items"].toArray();
    const auto directory = scope + "/records";
    const bool safeDirectory = QFileInfo(directory).canonicalFilePath() == directory;
    bool migrated = true;
    for (auto it = records.begin(); it != records.end(); ++it) {
        if (fileCancelled(cancel)) return false;
        const auto id = it.key();
        if (snapshot.records.contains(id)) continue;
        auto record = it.value().toObject();
        if (!record.contains("book")) {
            for (const auto &item : items) {
                const auto book = item.toObject();
                if (book["selectedFile"].toObject()["id"].toInt() == id.toInt()) {
                    record["book"] = DownloadRecord::serverBook(book);
                    break;
                }
            }
        }
        if (!record.contains("filename")) record["filename"] = id + ".epub";
        if (recordPath(scope, id, record).isEmpty()) {
            migrated = false;
            continue;
        }
        // A failed migration keeps the original registry for the next start.
        // Do not overwrite an existing record that could not be read.
        const auto destination = directory + "/" + id + ".json";
        const QFileInfo existing(destination);
        if (!safeDirectory || existing.exists() || existing.isSymLink() ||
            !writeObject(destination, record) || readObject(destination) != record) {
            migrated = false;
        } else {
            snapshot.stamps[id] = fileStamp(destination);
        }
        snapshot.records[id] = record;
    }
    return migrated && !fileCancelled(cancel) && fileStamp(oldPath) == oldStamp &&
           QFile::rename(oldPath, scope + "/downloads-v1.json");
}
}

Snapshot load(const QString &scope, const FileCancellation &cancel) {
    Snapshot snapshot;
    if (scope.isEmpty() || fileCancelled(cancel)) return snapshot;
    const bool readable = readRecords(scope, snapshot, cancel);
    if (fileCancelled(cancel)) return {};
    const bool migrated = migrate(scope, snapshot, cancel);
    const auto &records = snapshot.records;
    for (auto it = records.begin(); it != records.end(); ++it) {
        if (fileCancelled(cancel)) return {};
        const auto record = it.value().toObject();
        const QSet<int> keys{record["bookId"].toInt(), record["book"].toObject()["id"].toInt()};
        for (int key : keys) snapshot.index[key].append(it.key());
        snapshot.files[it.key().toInt()] = availableRecord(scope, it.key(), record);
    }
    if (fileCancelled(cancel)) return {};
    snapshot.cleanup = readable && migrated;
    if (snapshot.cleanup) QFile::remove(scope + "/catalog.json");
    return snapshot;
}
}
