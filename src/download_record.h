#pragma once

#include "book_file.h"
#include <QJsonObject>
#include <QStringList>
#include <variant>

namespace DownloadRecord {
// Absent fields are untouched. A present null is written; removal is explicit.
QJsonObject update(QJsonObject local, const QJsonObject &fields, const QStringList &remove = {});
QJsonObject serverBook(const QJsonObject &book);
QJsonObject detailedBook(const QJsonObject &response);
void applyRating(QJsonObject &book, const QJsonObject &server);
QJsonObject mergeBook(const QJsonObject &local, const QJsonObject &server);
enum class Section { Progress, Status };
QJsonObject profileState(const QJsonObject &record, Section section, const QString &profile);
void setProfileState(QJsonObject &record, Section section, const QString &profile, QJsonObject state);
void clearFileErrors(QJsonObject &record);

struct ApplyRemote { QJsonObject remote; QString local; };
struct Upload { QJsonObject outgoing; };
using ProgressIntent = std::variant<ApplyRemote, Upload>;
QJsonObject withoutIntent(QJsonObject state);
QJsonObject withIntent(QJsonObject state, const ProgressIntent &intent);
QJsonObject confirmedProgress(const QJsonObject &state, const QString &profile,
                              const QString &local, const QJsonObject &remote);
struct RegisteredCopy {
    int bookId;
    FileId fileId;
    QString filename, directory, format;
    QByteArray sha256Hex;
    qint64 bytes;

    QJsonObject record(const QJsonObject &previous, const QJsonObject &book) const;
};
}
