#include "launcher.h"
#include "file_commit.h"
#include <QDir>
#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QSaveFile>

namespace {
constexpr qint64 maxViewBytes = 1024 * 1024;

QByteArray readView(const QString &path, const FileStamp &stamp) {
    QFile file(path);
    if (!stamp.valid || stamp.bytes > maxViewBytes || !file.open(QIODevice::ReadOnly) ||
        fileStamp(file.handle()) != stamp) return {};
    const auto bytes = file.read(maxViewBytes + 1);
    if (bytes.size() != stamp.bytes || file.error() != QFileDevice::NoError ||
        fileStamp(file.handle()) != stamp || fileStamp(path) != stamp) return {};
    return bytes;
}

bool validView(const QJsonObject &root) {
    const auto apps = root.value("applications");
    const auto entry = apps.toObject().value("U_bookorbit");
    if (!apps.isObject() || (!entry.isUndefined() && !entry.isObject())) return false;
    for (const auto &group : root.value("view").toObject().value("groups").toArray())
        if (group.toObject().value("apps").isArray()) return true;
    return false;
}

QString ensureBackup(const QString &path, const QByteArray &original) {
    const auto stamp = fileStamp(path);
    if (stamp.valid) {
        // An earlier installation may already have replaced the backup but
        // failed to sync its directory. Never replace that first working copy.
        if (!validView(QJsonDocument::fromJson(readView(path, stamp)).object()))
            return "Invalid desktop configuration backup";
        QString error;
        if (!confirmFile(path, &error)) return "Cannot confirm desktop backup: " + error;
        if (fileStamp(path) != stamp) return "Desktop backup changed";
        return {};
    }
    if (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) return "Unsafe desktop configuration backup";
    const auto saved = saveDurable(path, original, &stamp);
    if (saved.state != FileCommitState::Complete) return "Cannot back up desktop configuration: " + saved.detail;
    if (readView(path, fileStamp(path)) != original) return "Desktop backup changed";
    return {};
}
}

QString installLauncher(const QString &storageRoot) {
    const QString configPath = storageRoot + "/system/config/desktop/view.json";
    const auto stamp = fileStamp(configPath);
    const auto original = readView(configPath, stamp);
    if (original.isEmpty()) return "Cannot read desktop configuration";
    auto root = QJsonDocument::fromJson(original).object();
    if (!validView(root)) return "Invalid desktop configuration";
    auto applications = root.value("applications").toObject();
    const auto previous = applications.value("U_bookorbit");
    auto entry = previous.toObject();
    // NewTask uses this path literally, unlike the desktop icon loader.
    entry["path"] = storageRoot + "/applications/bookorbit.app";
    entry["title"] = "BookOrbit";
    for (const auto &key : {QStringLiteral("icon"), QStringLiteral("focused_icon")}) {
        auto icon = entry.value(key).toObject();
        icon["path"] = key == "icon" ? "applications/bookorbit/icons/bookorbit.bmp" : "applications/bookorbit/icons/bookorbit_f.bmp";
        entry[key] = icon;
    }
    auto view = root.value("view").toObject();
    auto groups = view.value("groups").toArray();
    int destination = -1;
    bool listed = false;
    for (int i = 0; i < groups.size(); ++i) {
        const auto apps = groups[i].toObject().value("apps");
        if (!apps.isArray()) continue;
        if (destination < 0) destination = i;
        listed |= apps.toArray().contains("U_bookorbit");
    }
    if (!listed) {
        if (destination < 0) return "No desktop application group";
        auto group = groups[destination].toObject();
        auto apps = group.value("apps").toArray();
        apps.append("U_bookorbit");
        group["apps"] = apps;
        groups[destination] = group;
        view["groups"] = groups;
        root["view"] = view;
    }

    const bool replacing = previous != entry || !listed;
    if (replacing) {
        const auto error = ensureBackup(configPath + ".bookorbit-backup", original);
        if (!error.isEmpty()) return error;
    }
    const QString iconDir = storageRoot + "/applications/bookorbit/icons";
    QImage icon(":/icons/launcher.png");
    if (icon.isNull()) return "Cannot read launcher icon resource";
    icon = icon.scaled(120, 120, Qt::KeepAspectRatio, Qt::SmoothTransformation)
               .convertToFormat(QImage::Format_Grayscale8).convertToFormat(QImage::Format_Indexed8);
    if (!QDir().mkpath(iconDir)) return "Cannot create launcher icon directory";
    for (const auto *name : {"bookorbit.bmp", "bookorbit_f.bmp"}) {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        if (!icon.save(&buffer, "BMP")) return "Cannot encode launcher icon";
        icon.invertPixels();
        QFile current(iconDir + '/' + name);
        if (current.open(QIODevice::ReadOnly) && current.size() == bytes.size() && current.readAll() == bytes)
            continue;
        QSaveFile output(current.fileName());
        if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit())
            return output.errorString();
    }
    if (!replacing) {
        // Retry an unconfirmed replacement without changing the visible file or backup.
        QString error;
        if (!confirmFile(configPath, &error)) return "Cannot confirm desktop configuration: " + error;
        return readView(configPath, stamp) == original ? QString{} : QStringLiteral("Desktop configuration changed");
    }
    applications["U_bookorbit"] = entry;
    root["applications"] = applications;
    const auto updated = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (updated.size() > maxViewBytes) return "Desktop configuration too large";
    if (readView(configPath, stamp) != original) return "Desktop configuration changed";
    const auto saved = saveDurable(configPath, updated, &stamp);
    if (saved.state != FileCommitState::Complete) return "Cannot save desktop configuration: " + saved.detail;
    if (readView(configPath, fileStamp(configPath)) != updated) return "Desktop configuration changed";
    return {};
}
