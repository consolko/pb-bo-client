#include "reader_database.h"
#include <QSqlQuery>
#include <QSqlError>
#include <QFileInfo>

ReaderRecents readReaderRecents(const QString &database, const QStringList &paths, const QString &profile,
                                const FileCancellation &cancel, int *batches) {
    return ReaderDatabase(database).recents(paths, profile, cancel, batches);
}

ReaderRecents ReaderDatabase::recents(const QStringList &paths, const QString &profile,
                                      const FileCancellation &cancel, int *batches) const {
    ReaderRecents result; result.profile=profile;
    if (batches) *batches=0;
    if (!active || fileCancelled(cancel)) return result;
    bool ok=true;
    const QMap<QString,QStringList> columns{
        {"files",{"book_id","folder_id","filename"}}, {"folders",{"id","name"}},
        {"profiles",{"id","name"}}, {"books_settings",{"bookid","profileid","opentime"}}};
    for (auto it=columns.begin();it!=columns.end() && ok;++it) {
        QSqlQuery schema(db); QStringList found;
        ok=schema.exec("PRAGMA table_info("+it.key()+")");
        while (ok && schema.next()) found << schema.value(1).toString();
        if (schema.lastError().isValid()) return result;
        for (const auto &column:it.value()) ok=ok && found.contains(column);
    }
    if (!ok) return result;
    qint64 profileId=0;
    {
        QSqlQuery query(db);
        if (!query.prepare("SELECT id FROM profiles WHERE name=? OR (?='' AND name='default' AND (SELECT COUNT(*) FROM profiles)=1)")) return result;
        query.addBindValue(profile); query.addBindValue(profile);
        if (!query.exec() || !query.next()) return result;
        profileId=query.value(0).toLongLong();
        if (query.next() || query.lastError().isValid()) return result;
    }
    QStringList unique=paths; unique.removeDuplicates();
    for (int offset=0;offset<unique.size() && ok;offset+=200) {
        if (fileCancelled(cancel)) { ok=false; break; }
        const auto batch=unique.mid(offset,200);
        QStringList values; for (int i=0;i<batch.size();++i) values << "(?,?,?)";
        QSqlQuery query(db);
        ok=query.prepare("WITH requested(path,folder,filename) AS (VALUES "+values.join(',')+") "
            "SELECT r.path,f.book_id,s.opentime FROM requested r JOIN folders d ON d.name=r.folder "
            "JOIN files f ON f.folder_id=d.id AND f.filename=r.filename "
            "LEFT JOIN books_settings s ON s.bookid=f.book_id AND s.profileid=? WHERE f.book_id>0");
        for (const auto &path:batch) {
            const QFileInfo info(path);
            query.addBindValue(path); query.addBindValue(info.absolutePath()); query.addBindValue(info.fileName());
        }
        query.addBindValue(profileId);
        if (batches) ++*batches;
        ok=ok && query.exec();
        while (ok && query.next()) {
            const QString path=query.value(0).toString();
            if (result.files.contains(path) || fileCancelled(cancel)) { ok=false; break; }
            result.files.insert(path,{query.value(1).toLongLong(),qMax(qint64(0),query.value(2).toLongLong())});
        }
        ok=ok && !query.lastError().isValid();
    }
    result.available=ok && !fileCancelled(cancel);
    if (!result.available) result.files.clear();
    return result;
}
