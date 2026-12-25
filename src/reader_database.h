#pragma once

#include "device.h"
#include <QSqlDatabase>
#include <optional>

// One short read transaction on the native explorer database in the caller's thread.
// Queries stay inside these methods so no caller can retain a database handle.
class ReaderDatabase {
public:
    struct Position {
        QString value;
        qint64 bookId;
        bool completed;
    };

    explicit ReaderDatabase(const QString &path);
    ~ReaderDatabase();
    Q_DISABLE_COPY_MOVE(ReaderDatabase)

    bool indexed(const QString &path) const;
    std::optional<Position> position(const QString &path, const QString &profile) const;
    ReaderRecents recents(const QStringList &paths, const QString &profile,
                          const FileCancellation &cancel, int *batches) const;

#ifdef BOOKORBIT_SQLITE_CHECK
    inline static int openAttempts = 0;
#endif

private:
    const QString name;
    QSqlDatabase db;
    bool active;
};

ReaderFileState resolveReaderFileState(const QString &database, const QString &profile, const QString &path,
                                       QStringList openBooks, int found);
