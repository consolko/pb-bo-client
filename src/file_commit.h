#pragma once
#include <QString>
#include <QByteArray>
class QSaveFile;
struct FileStamp;

enum class FileCommitState { FailedBeforeReplace, ReplacedUnconfirmed, Complete };
struct FileCommitResult { FileCommitState state; QString detail; };
FileCommitResult commitFile(QSaveFile &file, const FileStamp *expected = nullptr);
// A supplied stamp guards replacement. An invalid stamp means the name must still be absent.
FileCommitResult saveDurable(const QString &path, const QByteArray &data, const FileStamp *expected = nullptr);
FileCommitResult moveDurable(const QString &source,const QString &destination);
bool syncDirectory(const QString &path,QString *error=nullptr);
bool confirmFile(const QString &path,QString *error=nullptr);
bool makeDurableDirectory(const QString &path,QString *error=nullptr);

struct FileStamp {
    quint64 device=0,inode=0;
    qint64 bytes=0,modified=0,changed=0;
    bool valid=false;
    bool operator==(const FileStamp &) const = default;
};
FileStamp fileStamp(const QString &path);
FileStamp fileStamp(int descriptor);
