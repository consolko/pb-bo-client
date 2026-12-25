#pragma once
#include <QAbstractListModel>
#include <QVariant>

class LibraryModel : public QAbstractListModel {
    Q_OBJECT
    struct Row { int id; QVariantMap value; };
    QList<Row> rows;
    QHash<int,int> positions;
    mutable QVariantList cachedSnapshot;
    mutable bool snapshotDirty=true;
    void indexRows(int first,int last);
public:
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex &parent={}) const override { return parent.isValid() ? 0 : rows.size(); }
    QVariant data(const QModelIndex &index,int role) const override;
    QHash<int,QByteArray> roleNames() const override;
    QVariantList snapshot() const;
    Q_INVOKABLE int rowFor(int bookId) const;
    Q_INVOKABLE int idAt(int row) const { return row>=0 && row<rows.size() ? rows[row].id : 0; }
    void update(int row,const QVariantMap &value);
    void insert(int row,const QVariantMap &value);
    void remove(int row);
    void move(int from,int to);
    void replace(const QVariantList &values,bool reset);
#ifdef BOOKORBIT_TEST_HTTP
    mutable quint64 lookups=0,indexVisits=0,sequenceVisits=0,snapshots=0;
#endif
};
