#include "sync_model.h"

int syncStateRank(const QString &state) {
    static const QStringList syncPriority{"conflict","file","firmware","position","reader","reader_unknown","error","auth","pending","uncertain","network","unknown","synced"};
    return syncPriority.indexOf(state);
}

QHash<int,QByteArray> SyncModel::roleNames() const {
    static const QHash<int,QByteArray> names{{Key,"key"},{Title,"title"},{Author,"author"},{State,"state"},{Label,"label"},{Group,"group"},{Files,"files"},{SortKey,"sortKey"},{Data,"modelData"}};
    return names;
}
QVariant SyncModel::data(const QModelIndex &index,int role) const {
    if (!index.isValid() || index.row()<0 || index.row()>=rows.size()) return {};
    const auto &row=rows[index.row()];
    if (role==Data) return row;
    if (role==SortKey) return QVariantList{row.value("state"),row.value("title"),row.value("key")};
    return row.value(QString::fromLatin1(roleNames().value(role)));
}
QVariantMap SyncModel::get(const QString &key) const {
    const int row=positions.value(key,-1); return row<0 ? QVariantMap{} : rows[row];
}
void SyncModel::put(const QString &key,const QVariantMap &value) {
    int row=positions.value(key,-1);
    if (row<0) {
        if (value.isEmpty()) return;
        row=rows.size(); beginInsertRows({},row,row); rows.append(value); positions[key]=row; endInsertRows(); return;
    }
    if (value.isEmpty()) {
        beginRemoveRows({},row,row); positions.remove(key); rows.removeAt(row);
        for (int i=row;i<rows.size();++i) positions[rows[i].value("key").toString()]=i;
        endRemoveRows(); return;
    }
    const auto before=rows[row]; if (before==value) return;
    QList<int> roles;
    const auto names=roleNames();
    for (auto it=names.begin();it!=names.end();++it)
        if (it.key()!=SortKey && it.key()!=Data && before.value(QString::fromLatin1(it.value()))!=value.value(QString::fromLatin1(it.value()))) roles.append(it.key());
    if (before.value("state")!=value.value("state") || before.value("title")!=value.value("title")) roles.append(SortKey);
    roles.append(Data); rows[row]=value; emit dataChanged(index(row),index(row),roles);
}
void SyncModel::replace(const QList<QVariantMap> &values) {
    beginResetModel(); rows=values; positions.clear();
    for (int i=0;i<rows.size();++i) positions[rows[i].value("key").toString()]=i;
    endResetModel();
}
SyncProxy::SyncProxy(QObject *parent):QSortFilterProxyModel(parent) {
    setSortRole(SyncModel::SortKey); setFilterRole(SyncModel::Group); setFilterKeyColumn(0); sort(0);
}
bool SyncProxy::lessThan(const QModelIndex &a,const QModelIndex &b) const {
    const auto left=sourceModel()->data(a,SyncModel::SortKey).toList(),right=sourceModel()->data(b,SyncModel::SortKey).toList();
    const int l=syncStateRank(left[0].toString()),r=syncStateRank(right[0].toString());
    if (l!=r) return l<r;
    const int title=QString::localeAwareCompare(left[1].toString(),right[1].toString());
    return title ? title<0 : left[2].toString()<right[2].toString();
}
void SyncProxy::setFilter(const QString &value) {
    group=value; setFilterFixedString(value=="all" ? QString{} : value);
}
