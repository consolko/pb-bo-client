#pragma once

#include "i18n.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QVariantMap>
#include <functional>
#include <utility>
#include <variant>

class BookOrbitSession;
class DownloadRegistry;
class CoverCache;
class FileExecutor;

class Catalog : public QObject {
    Q_OBJECT
public:
    Catalog(BookOrbitSession &session, DownloadRegistry &registry, CoverCache &covers);

    static constexpr int pageSize = 10;
    static constexpr int catalogQueryLimit = 200;
    static constexpr int extendedQueryLimit = 500; // Downloads and a single collection.
    bool localView() const { return tab == DownloadsTab; }
    const QJsonArray &items() const { return current.items; }
    int page() const { return current.page; }
    int total() const { return current.total; }
    QString query() const { return current.query; }
    int collectionId() const { return current.collection; }
    QString collectionName() const { return current.name; }
    bool collectionsView() const { return tab == CollectionsTab && !current.collection; }
    QVariantList collections() const { return collectionItems.toVariantList(); }
    bool detailVisible() const { return !detail.isEmpty(); }
    const QJsonObject &detailBook() const { return detail; }
    const UiMessage &detailMessage() const { return notice; }
    QSet<int> visibleCoverIds() const;

    void clearNavigation();
    void selectTab(int index);
    void showDownloaded(bool value);
    void showCollections();
    void showCollectionList();
    void openCollection(int id, const QString &name, double catalogY, double detailY, const QVariantMap &navigation);
    QVariantMap backFromCollection();
    void refresh(int targetPage = 0, QString query = {});
    void showDetail(QJsonObject book, QJsonObject saved, bool preserveDownloadRetry);
    void showSyncFile(QJsonObject book);
    void refreshDetail();
    void closeDetail();
    bool selectFile(int fileId);
    bool updateProgress(int bookId, const std::function<QJsonObject(QJsonObject)> &update);
    bool failDetail(const UiMessage &error);
    bool canRetry() const;
    void retry();

    void registryReady(bool startup);
    void sessionRestored();
    void cancelStartup();

    // Foreground requests share the application's interactive network and refresh policy.
    enum class Request { Read, Book, Collections, CatalogQuery };
    using Callback = std::function<void(const QJsonObject &)>;
    using Current = std::function<bool()>;
    void resolveMerge(int targetId, FileExecutor &executor, const Current &valid);
    void bookMoved(int fromId, const QJsonObject &book);
    std::function<void(Request, const QString &, const QJsonObject &, const Callback &, const Current &)> request;
    std::function<void(const std::function<void()> &)> restoreSession;
    std::function<QJsonObject(QJsonObject)> selectBookFile;
    std::function<bool()> busy;
    std::function<quint64()> operationGeneration;

signals:
    void browseViewAboutToChange();
    void browseViewChanged(bool restore);
    void browseResultsAboutToChange(bool keepAnchor, int direction);
    void browseResultsChanged();
    void browseSessionReset();
    void viewChanged();
    void pageChanged();
    void catalogChanged();
    void detailChanged();
    void refreshRecents();
    void cleanupCovers();
    void started(const UiMessage &message, int bookId, int fileId);
    void finished(const UiMessage &message, bool success, const QString &operation);
    void startupFailed(const UiMessage &message);
    void unauthorized();

private:
#if defined(BOOKORBIT_TEST_HTTP) || defined(BOOKORBIT_CHECK_ACCESS)
    friend struct ClientWorkerCheck;
#endif
    enum BrowseTab { DownloadsTab, CatalogTab, CollectionsTab };
    struct BrowsePage {
        QJsonArray items;
        int page = 0, total = 0, collection = 0;
        QString query, name;
        bool loaded = false;
    };
    struct HistoryItem {
        BrowseTab tab;
        BrowsePage page;
        QJsonObject detail;
        UiMessage notice;
        double catalogY, detailY;
        QVariantMap navigation;
    };
    struct PageRequest { int page; QString query; int collection; };
    struct PageResult {
        UiMessage message;
        bool saved = false;
        int lastPage = -1;
    };
    struct DetailRequest { quint64 generation; };
    struct CollectionsRequest {};
    using Retry = std::variant<std::monostate, PageRequest, DetailRequest, CollectionsRequest>;

    void changeView(BrowseTab target, BrowsePage page, bool restore = true);
    Current currentView() const;
    void loadCollections();
    void loadStartupCatalog();
    void requestPage(const PageRequest &page, const Current &valid, bool canCorrect);
    PageResult applyPage(const QJsonObject &response, const PageRequest &page, bool background);

    BookOrbitSession &session;
    DownloadRegistry &registry;
    CoverCache &covers;
    BrowseTab tab = DownloadsTab;
    BrowsePage current, catalogPage, collectionsPage;
    QList<HistoryItem> history;
    QJsonArray collectionItems;
    QJsonObject detail;
    UiMessage notice;
    Retry pending;
    quint64 detailGeneration = 0, viewGeneration = 0, startupGeneration = 0;
    bool collectionListLoaded = false, browseRequested = false, startupPending = false;
    int deferredTab = -1;
};
