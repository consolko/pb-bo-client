#pragma once
#include "book_file.h"
#include "library_model.h"
#include "sync_model.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

class Client;
QString authorNames(const QJsonArray &authors);

struct PresentationWork;

class LibraryProjection : public QObject {
    Q_OBJECT
    const Client &source;
    struct LibraryRow { QJsonObject book; QVariantMap summary,recent; QString search; };
    QList<LibraryRow> libraryRows;
    QHash<int,int> libraryIndex;
    QSet<int> changedBooks;
    QHash<int,QString> libraryFiles,syncFiles;
    QVariantMap libraryRecent, cachedSyncSummary;
    LibraryModel libraryModel;
    SyncModel syncRows;
    SyncProxy syncView;
    QSet<QString> changedSyncGroups;
    QSet<int> changedUnsupported,unsupportedBooks;
    bool modelObserved=false, syncObserved=false, preservingLibraryAnchor=false;
    bool libraryDirty=true, libraryOrderDirty=true, libraryFilterDirty=true, syncDirty=true;
    bool libraryPending=false, syncPending=false;

    void ensureLibrary();
    void invalidateSyncBook(int bookId);
    QVariantMap syncGroup(const QString &key);
    LibraryRow libraryRow(QJsonObject book);
    bool libraryLess(const LibraryRow &left,const LibraryRow &right) const;
    bool libraryMatches(const LibraryRow &row) const;
    void indexLibrary();
    void updateRecent();
public:
    explicit LibraryProjection(Client &client);
    void invalidateLibrary(bool data=true);
    void invalidateOrder();
    void invalidateSync();
    void invalidateBook(int bookId,bool sync=true);
    void recordChanged(const QString &id,const QJsonObject &before,const QJsonObject &after);
    bool bookChanged(int bookId) const { return changedBooks.contains(bookId); }
    void setFileSnapshot(const QHash<int,QString> &files);
    void forgetFile(int fileId);
    bool updateFile(int fileId,const QString &path);
    void publish();
    QVariantList books();
    QAbstractItemModel *bookModel();
    QVariantMap recentBook();
    QJsonArray visibleItems(bool applyQuery);
    QVariantList syncBooks();
    QVariantMap syncSummary();
    QAbstractItemModel *syncModel();
    QString syncFilter() const { return syncView.filter(); }
    bool setSyncFilter(const QString &value);
    QVariantMap syncBookDetails(const QString &key);
#ifdef BOOKORBIT_TEST_HTTP
    void addModelCounters(PresentationWork &work) const;
    void resetModelCounters();
#endif
signals:
    void libraryChanged();
    void syncSummaryChanged();
    void libraryAboutToReset();
    void libraryReset();
};
