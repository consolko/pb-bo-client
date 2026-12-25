#pragma once

#include "book_file.h"
#include <QJsonObject>
#include <QStringList>

namespace DownloadRecord {
// Absent fields are untouched. A present null is written; removal is explicit.
QJsonObject update(QJsonObject local, const QJsonObject &fields, const QStringList &remove = {});
QJsonObject serverBook(const QJsonObject &book);
QJsonObject detailedBook(const QJsonObject &response);
void applyRating(QJsonObject &book, const QJsonObject &server);
QJsonObject mergeBook(const QJsonObject &local, const QJsonObject &server);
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
