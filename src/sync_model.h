#pragma once
#include <QAbstractListModel>
#include <QSortFilterProxyModel>
#include <QVariant>

int syncStateRank(const QString &state);

class SyncModel : public QAbstractListModel {
    Q_OBJECT
    QList<QVariantMap> rows;
    QHash<QString,int> positions;
public:
    using QAbstractListModel::QAbstractListModel;
    enum Role { Key=Qt::UserRole+1,Title,Author,State,Label,Group,Files,SortKey,Data };
    int rowCount(const QModelIndex &parent={}) const override { return parent.isValid() ? 0 : rows.size(); }
    QVariant data(const QModelIndex &index,int role) const override;
    QHash<int,QByteArray> roleNames() const override;
    QVariantMap get(const QString &key) const;
    void put(const QString &key,const QVariantMap &value);
    void replace(const QList<QVariantMap> &values);
};
class SyncProxy : public QSortFilterProxyModel {
    QString group="all";
    bool lessThan(const QModelIndex &a,const QModelIndex &b) const override;
public:
    explicit SyncProxy(QObject *parent=nullptr);
    QString filter() const { return group; }
    void setFilter(const QString &value);
};
