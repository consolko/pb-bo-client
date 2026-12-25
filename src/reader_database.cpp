#include "reader_database.h"
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <utility>

ReaderDatabase::ReaderDatabase(const QString &path)
    : name("bookorbit-reader-" + QUuid::createUuid().toString(QUuid::WithoutBraces)),
      db(QSqlDatabase::addDatabase("QSQLITE", name)) {
    db.setDatabaseName(path);
    db.setConnectOptions("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=100");
#ifdef BOOKORBIT_SQLITE_CHECK
    ++openAttempts;
#endif
    active = db.open() && db.transaction();
}

ReaderDatabase::~ReaderDatabase() {
    if (active) db.rollback(); // Release the WAL snapshot without modifying the native database.
    db.close();
    db = QSqlDatabase();
    QSqlDatabase::removeDatabase(name);
}

bool ReaderDatabase::indexed(const QString &path) const {
    if (!active) return false;
    QSqlQuery query(db);
    if (!query.prepare("SELECT 1 FROM files JOIN folders ON folders.id=files.folder_id "
                       "WHERE folders.name=? AND files.filename=? AND files.book_id>0 LIMIT 1")) return false;
    const QFileInfo file(path);
    query.addBindValue(file.absolutePath());
    query.addBindValue(file.fileName());
    return query.exec() && query.next();
}

std::optional<ReaderDatabase::Position> ReaderDatabase::position(const QString &path, const QString &profile) const {
    if (!active) return {};
    QSqlQuery query(db);
    // U634 returns NULL when profiles are disabled. Only an unambiguous default is safe.
    if (!query.prepare("SELECT s.position, f.book_id, s.completed FROM files f JOIN folders d ON d.id=f.folder_id "
                       "JOIN profiles p ON (p.name=? OR (?='' AND p.name='default' AND (SELECT COUNT(*) FROM profiles)=1)) "
                       "LEFT JOIN books_settings s ON s.bookid=f.book_id AND s.profileid=p.id "
                       "WHERE d.name=? AND f.filename=? AND f.book_id>0")) return {};
    const QFileInfo file(path);
    query.addBindValue(profile);
    query.addBindValue(profile);
    query.addBindValue(file.absolutePath());
    query.addBindValue(file.fileName());
    if (!query.exec() || !query.next()) return {};
    const Position result{query.value(0).toString(), query.value(1).toLongLong(), query.value(2).toInt() == 1};
    if (query.next() || query.lastError().isValid() || result.bookId <= 0) return {};
    return result;
}

ReaderFileState resolveReaderFileState(const QString &database, const QString &profile, const QString &path,
                                       QStringList openBooks, int found) {
    if (found < 0) return ReaderFileState::Unknown;
    bool matched = openBooks.removeAll(path) > 0;
    if (!openBooks.isEmpty()) {
        // Different paths can refer to one native book. Check every subtask even
        // after a match: an unreadable path keeps the overall state unknown.
        openBooks.removeDuplicates();
        const ReaderDatabase snapshot(database);
        const auto target = snapshot.position(path, profile);
        if (!target) return ReaderFileState::Unknown;
        for (const auto &book : std::as_const(openBooks)) {
            const auto open = snapshot.position(book, profile);
            if (!open) return ReaderFileState::Unknown;
            if (open->bookId == target->bookId) matched = true;
        }
    }
    if (matched) return ReaderFileState::Open;
    return found == 0 ? ReaderFileState::Closed : ReaderFileState::Unknown;
}
