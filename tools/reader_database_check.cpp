#include "reader_database.h"
#include <QCoreApplication>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

namespace {
using State = ReaderFileState;
const QString target = "/books/target.epub";
const QString alias = "/books/alias.epub";
const QString other = "/books/other.epub";
const QString missing = "/books/missing.epub";

void check(bool ok, const char *label) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", label);
    std::exit(1);
}

void exec(const QSqlDatabase &writer, const QString &sql) {
    QSqlQuery query(writer);
    if (!query.exec(sql)) {
        std::fprintf(stderr, "%s\n", qPrintable(query.lastError().text()));
        check(false, qPrintable(sql));
    }
}

void createFixture(QSqlDatabase &writer, const QString &path, bool exclusive) {
    writer.setDatabaseName(path);
    check(writer.open(), "open a synthetic explorer database");
    if (exclusive) exec(writer, "PRAGMA locking_mode=EXCLUSIVE");
    QSqlQuery journal(writer);
    check(journal.exec("PRAGMA journal_mode=WAL") && journal.next() && journal.value(0).toString() == "wal",
          "fixture uses WAL");
    journal.finish();
    check(writer.transaction(), "start fixture transaction");
    exec(writer, "CREATE TABLE files(book_id INTEGER, folder_id INTEGER, filename TEXT)");
    exec(writer, "CREATE TABLE folders(id INTEGER, name TEXT)");
    exec(writer, "CREATE TABLE profiles(id INTEGER, name TEXT)");
    exec(writer, "CREATE TABLE books_settings(bookid INTEGER, profileid INTEGER, position TEXT, completed INTEGER, opentime INTEGER)");
    exec(writer, "INSERT INTO folders VALUES(1, '/books')");
    exec(writer, "INSERT INTO files VALUES(1,1,'target.epub'),(1,1,'alias.epub'),(2,1,'other.epub'),(3,1,'third.epub')");
    exec(writer, "INSERT INTO profiles VALUES(1,'default')");
    exec(writer, "INSERT INTO books_settings VALUES(1,1,'before',0,10)");
    check(writer.commit(), "commit the fixture");
}

// Keep the per-path opening pattern of 653563e as the control, using the
// same position query, SQLite driver and WAL data as the current implementation.
State perPath(const QString &database, const QStringList &books, int found) {
    if (found < 0) return State::Unknown;
    bool matched = false;
    qint64 targetId = 0;
    for (const auto &book : books) {
        if (book == target) {
            matched = true;
            continue;
        }
        if (!targetId) {
            const auto row = ReaderDatabase(database).position(target, "default");
            if (!row) return State::Unknown;
            targetId = row->bookId;
        }
        const auto row = ReaderDatabase(database).position(book, "default");
        if (!row) return State::Unknown;
        if (row->bookId == targetId) matched = true;
    }
    if (matched) return State::Open;
    return found == 0 ? State::Closed : State::Unknown;
}

void compare(const QString &database, const char *label, const QStringList &books, int found,
             State expected, int oldOpens, int newOpens) {
    const auto start = ReaderDatabase::openAttempts;
    const auto before = perPath(database, books, found);
    const auto middle = ReaderDatabase::openAttempts;
    const auto after = resolveReaderFileState(database, "default", target, books, found);
    const auto end = ReaderDatabase::openAttempts;
    std::printf("SQLite openings per call, %s: %d -> %d, %s\n", label, middle - start, end - middle,
                after == State::Closed ? "Closed" : after == State::Open ? "Open" : "Unknown");
    check(before == expected && after == expected && middle - start == oldOpens && end - middle == newOpens, label);
    check(QSqlDatabase::connectionNames() == QStringList{"writer"}, "each state lookup releases its snapshot");
}

void unavailable(const QString &path) {
    check(!ReaderDatabase(path).indexed(target) && !ReaderDatabase(path).position(target, "default") &&
          !readReaderRecents(path, {target}, "default").available &&
          resolveReaderFileState(path, "default", target, {other}, 0) == State::Unknown,
          "unavailable database cannot yield a valid index, position, history or closed state");
    check(QSqlDatabase::connectionNames() == QStringList{"writer"}, "failed reads remove every connection");
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    constexpr qint64 low = std::numeric_limits<qint32>::min(), high = std::numeric_limits<qint32>::max();
    static_assert(readerTimestamp<qint32>(low) == low && readerTimestamp<qint32>(high) == high);
    static_assert(!readerTimestamp<qint32>(low - 1) && !readerTimestamp<qint32>(high + 1));
    static_assert(readerTimestamp<long>(0) == 0);

    QTemporaryDir directory;
    check(directory.isValid(), "create isolated fixture directory");
    const auto path = directory.filePath("explorer.db");
    {
        auto writer = QSqlDatabase::addDatabase("QSQLITE", "writer");
        createFixture(writer, path, false);
        {
            const ReaderDatabase first(path);
            const auto before = first.position(target, "");
            check(before && before->value == "before" && !before->completed && first.indexed(target),
                  "unnamed profile resolves the only default");
            exec(writer, "UPDATE books_settings SET position='after', completed=1 WHERE bookid=1");
            {
                const ReaderDatabase second(path);
                const auto after = second.position(target, "default");
                check(after && after->value == "after" && after->completed && second.indexed(target) &&
                      QSqlDatabase::connectionNames().size() == 3, "overlapping reads see separate WAL snapshots");
                for (const auto &name : QSqlDatabase::connectionNames()) {
                    if (name == "writer") continue;
                    check(QSqlDatabase::database(name, false).connectOptions() == "QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=100",
                          "both connections remain read-only with a 100 ms timeout");
                }
            }
            const auto stillBefore = first.position(target, "default");
            check(stillBefore && stillBefore->value == "before" && QSqlDatabase::connectionNames().size() == 2,
                  "closing the second reader leaves the first snapshot valid");
        }
        check(QSqlDatabase::connectionNames() == QStringList{"writer"}, "both read connections removed");
        compare(path, "no books", {}, 0, State::Closed, 0, 0);
        compare(path, "direct", {target}, 1, State::Open, 0, 0);
        compare(path, "alias", {alias}, 0, State::Open, 2, 1);
        compare(path, "several subtasks", {other, "/books/third.epub", other}, 0, State::Closed, 4, 1);
        compare(path, "missing after alias", {alias, missing}, 0, State::Unknown, 3, 1);
        compare(path, "unconfirmed task", {other}, 1, State::Unknown, 2, 1);
        compare(path, "task lookup failed", {other}, -1, State::Unknown, 0, 0);
        check(!ReaderDatabase(path).indexed(missing) && !ReaderDatabase(path).position(missing, "default"),
              "unknown path has neither an index nor a position");
        exec(writer, "INSERT INTO profiles VALUES(2,'other')");
        check(!ReaderDatabase(path).position(target, "") &&
              resolveReaderFileState(path, "", target, {alias}, 0) == State::Unknown,
              "ambiguous current profile prevents alias resolution");
        exec(writer, "INSERT INTO files VALUES(4,1,'target.epub')");
        check(!ReaderDatabase(path).position(target, "default") &&
              resolveReaderFileState(path, "default", target, {other}, 0) == State::Unknown,
              "multiple native book IDs at one path are unsafe");
        const auto absent = directory.filePath("absent.db");
        unavailable(absent);
        check(!QFileInfo::exists(absent), "read-only open never creates the missing database");
        writer.close();
        const auto locked = directory.filePath("locked.db");
        createFixture(writer, locked, true);
        unavailable(locked);
    }
    QSqlDatabase::removeDatabase("writer");
    check(QSqlDatabase::connectionNames().isEmpty(), "all test connections removed");
}
