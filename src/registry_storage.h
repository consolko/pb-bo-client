#pragma once

#include "file_work.h"
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QStringList>

namespace RegistryStorage {
inline QString storageRoot() { return QStringLiteral("/mnt/ext1"); }
bool validId(const QString &id);
bool storagePath(const QString &path);
QString recordPath(const QString &scope, const QString &id, const QJsonObject &record);
QString availableRecord(const QString &scope, const QString &id, const QJsonObject &record);

struct Snapshot {
    QJsonObject records;
    QHash<QString, FileStamp> stamps;
    QMap<int, QStringList> index;
    QHash<int, QString> files;
    bool cleanup = false;
};

Snapshot load(const QString &scope, const FileCancellation &cancel);
}
