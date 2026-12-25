#include "library_model.h"
#include <algorithm>

namespace {
const QStringList libraryRoles{"bookId","title","author","seriesName","seriesIndex","readStatus","readingProgress",
    "fileId","format","fileCount","formats","localFormats","downloaded","readable","canSync","supported",
    "needsRepair","syncResult","pendingProgress","remoteFileChanged","hasConflict"};
}

QHash<int,QByteArray> LibraryModel::roleNames() const {
    QHash<int,QByteArray> result;
    for (int i=0;i<libraryRoles.size();++i) result[Qt::UserRole+1+i]=libraryRoles[i].toUtf8();
    return result;
}
QVariant LibraryModel::data(const QModelIndex &index,int role) const {
    const int name=role-Qt::UserRole-1;
    if (!index.isValid() || index.row()<0 || index.row()>=rows.size() || name<0 || name>=libraryRoles.size()) return {};
    return rows[index.row()].value.value(libraryRoles[name]);
}
QVariantList LibraryModel::snapshot() const {
    if (snapshotDirty) {
#ifdef BOOKORBIT_TEST_HTTP
        ++snapshots;
#endif
        cachedSnapshot.clear(); cachedSnapshot.reserve(rows.size());
        for (const auto &row:rows) cachedSnapshot.append(row.value);
        snapshotDirty=false;
    }
    return cachedSnapshot;
}

void LibraryModel::indexRows(int first,int last) {
    for (int i=first;i<=last;++i) {
#ifdef BOOKORBIT_TEST_HTTP
        ++indexVisits;
#endif
        positions[rows[i].id]=i;
    }
}
int LibraryModel::rowFor(int bookId) const {
#ifdef BOOKORBIT_TEST_HTTP
    ++lookups;
#endif
    return positions.value(bookId,-1);
}
void LibraryModel::update(int row,const QVariantMap &value) {
    const auto &before=rows[row].value; QList<int> roles;
    Q_ASSERT(rows[row].id==value.value("bookId").toInt());
    for (int i=0;i<libraryRoles.size();++i) if (before.value(libraryRoles[i])!=value.value(libraryRoles[i])) roles.append(Qt::UserRole+1+i);
    if (roles.isEmpty()) return;
    snapshotDirty=true; rows[row].value=value; emit dataChanged(index(row),index(row),roles);
}
void LibraryModel::insert(int row,const QVariantMap &value) {
    snapshotDirty=true; beginInsertRows({},row,row); rows.insert(row,{value.value("bookId").toInt(),value});
    indexRows(row,rows.size()-1); endInsertRows();
}
void LibraryModel::remove(int row) {
    snapshotDirty=true; beginRemoveRows({},row,row); positions.remove(rows[row].id); rows.removeAt(row);
    indexRows(row,rows.size()-1); endRemoveRows();
}
void LibraryModel::move(int from,int to) {
    if (from==to) return;
    snapshotDirty=true; beginMoveRows({},from,from,{},to>from ? to+1 : to); rows.move(from,to);
    indexRows(std::min(from,to),std::max(from,to)); endMoveRows();
}
void LibraryModel::replace(const QVariantList &values,bool reset) {
    bool same=rows.size()==values.size();
    if (same) for (int i=0;i<values.size();++i) {
#ifdef BOOKORBIT_TEST_HTTP
        ++sequenceVisits;
#endif
        if (rows[i].id!=values[i].toMap().value("bookId").toInt()) { same=false; break; }
    }
    if (same && !reset) {
        for (int i=0;i<values.size();++i) update(i,values[i].toMap());
        return;
    }
    snapshotDirty=true; beginResetModel(); rows.clear(); positions.clear(); rows.reserve(values.size());
    for (const auto &value:values) { const auto map=value.toMap(); rows.append({map.value("bookId").toInt(),map}); }
    indexRows(0,rows.size()-1); endResetModel();
}
