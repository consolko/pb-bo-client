#pragma once

#include "i18n.h"
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <optional>

namespace ReadingProgress {

struct Entry {
    QJsonObject position;
    // Empty when a non-empty row has no server timestamp suitable for a conditional write.
    QString editedAt;
};

struct Write {
    int fileId = 0;
    QJsonObject outgoing;
    QString editedAt;
};

enum class Status { Saved, Superseded, Uncertain };

struct Result {
    Status status = Status::Uncertain;
    Entry entry;
};

UiMessage compatibilityError(const QJsonObject &appInfo);
std::optional<Entry> forFile(const QJsonObject &response, int id, bool byBook = false);
bool validCfi(const QString &cfi);
std::optional<QJsonObject> payload(const QList<Write> &writes);
QHash<int, Result> results(const QJsonObject &response, const QList<Write> &writes);

} // namespace ReadingProgress
