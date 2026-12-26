#pragma once
#include <QObject>
#include "diagnostic_log.h"
#include "catalog.h"
#include "download_registry.h"
#include "download_job.h"
#include "progress_sync_job.h"
#include "library_verification_job.h"
#include "sync_batch.h"
#include "i18n.h"
#include "device.h"
#include "progress.h"
#include "covers.h"
#include "file_executor.h"
#include "bookorbit_session.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QUrl>
#include <QPointer>
#include <QVariantList>
#include <QHash>
#include <QSet>
#include "library_projection.h"
#include <functional>
#include <memory>
#include <variant>

#ifdef BOOKORBIT_TEST_HTTP
struct PresentationWork {
    quint64 libraryBuilds=0, librarySorts=0, localFileChecks=0, syncBuilds=0, syncSorts=0;
    quint64 recordWrites=0, metadataVisits=0, bookUpdates=0, syncUpdates=0;
    quint64 uploadPreparations=0,remotePreparations=0,conflictPreviews=0;
    quint64 modelLookups=0,modelIndexVisits=0,modelSequenceVisits=0,modelSnapshots=0;
    quint64 indexBuilds=0,indexVisits=0,recentPasses=0,recentVisits=0,syncReconciliations=0,syncSnapshots=0,coverDecodes=0;
    bool operator==(const PresentationWork &) const = default;
};
#endif

class Client : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList languageCodes READ languageCodes CONSTANT)
    Q_PROPERTY(QStringList languageNames READ languageNames CONSTANT)
    Q_PROPERTY(QString language READ language NOTIFY languageChanged)
    Q_PROPERTY(QAbstractItemModel* books READ bookModel CONSTANT)
    Q_PROPERTY(QVariantMap detail READ detail NOTIFY detailChanged)
    Q_PROPERTY(bool detailVisible READ detailVisible NOTIFY detailChanged)
    Q_PROPERTY(QVariantList collections READ collections NOTIFY catalogChanged)
    Q_PROPERTY(bool collectionsView READ collectionsView NOTIFY catalogChanged)
    Q_PROPERTY(int collectionId READ collectionId NOTIFY catalogChanged)
    Q_PROPERTY(QString collectionName READ collectionName NOTIFY catalogChanged)
    Q_PROPERTY(bool progressConflict READ progressConflict NOTIFY conflictChanged)
    Q_PROPERTY(QString conflictDescription READ conflictDescription NOTIFY conflictChanged)
    Q_PROPERTY(QVariantList conflictPositions READ conflictPositions NOTIFY conflictChanged)
    Q_PROPERTY(int conflictRevision READ conflictRevision NOTIFY conflictChanged)
    Q_PROPERTY(QVariantMap syncSummary READ syncSummary NOTIFY syncSummaryChanged)
    Q_PROPERTY(QAbstractItemModel* syncModel READ syncModel CONSTANT)
    Q_PROPERTY(QString syncFilter READ syncFilter WRITE setSyncFilter NOTIFY syncFilterChanged)
    Q_PROPERTY(QVariantMap feedback READ feedback NOTIFY feedbackChanged)
    Q_PROPERTY(QVariantMap syncBatch READ syncBatch NOTIFY syncBatchChanged)
    Q_PROPERTY(QString localQuery READ localQuery NOTIFY libraryChanged)
    Q_PROPERTY(QString catalogQuery READ catalogQuery NOTIFY catalogChanged)
    Q_PROPERTY(int searchLimit READ searchLimit NOTIFY catalogChanged)
    Q_PROPERTY(QString status READ status NOTIFY feedbackChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY operationChanged)
    Q_PROPERTY(bool libraryLoading READ libraryLoading NOTIFY libraryLoadingChanged)
    Q_PROPERTY(bool authenticated READ authenticated NOTIFY connectionChanged)
    Q_PROPERTY(int page READ page NOTIFY catalogChanged)
    Q_PROPERTY(int pageSize READ catalogPageSize CONSTANT)
    Q_PROPERTY(int total READ total NOTIFY catalogChanged)
    Q_PROPERTY(int coverRevision READ coverRevision NOTIFY coversChanged)
    Q_PROPERTY(QString server READ server NOTIFY connectionChanged)
    Q_PROPERTY(QString username READ username NOTIFY connectionChanged)
    Q_PROPERTY(QStringList accounts READ accounts NOTIFY connectionChanged)
    Q_PROPERTY(bool offlineOnly READ offlineOnly NOTIFY catalogChanged)
    Q_PROPERTY(bool downloading READ downloading NOTIFY operationChanged)
    Q_PROPERTY(bool downloadCancellable READ downloadCancellable NOTIFY operationChanged)
    Q_PROPERTY(bool verifyingLibrary READ verifyingLibrary NOTIFY operationChanged)
    Q_PROPERTY(bool canRetry READ canRetry NOTIFY operationChanged)
    Q_PROPERTY(QString storageRoot READ storageRoot CONSTANT)
    Q_PROPERTY(QString downloadDirectory READ downloadDirectory NOTIFY settingsChanged)
    Q_PROPERTY(QString diagnosticError READ diagnosticError NOTIFY settingsChanged)
    Q_PROPERTY(bool diagnosticLogging READ diagnosticLogging NOTIFY settingsChanged)
    Q_PROPERTY(QString diagnosticLogPath READ diagnosticLogPath CONSTANT)
    Q_PROPERTY(bool hasSavedSession READ hasSavedSession NOTIFY connectionChanged)
    Q_PROPERTY(QString sessionWarning READ sessionWarning NOTIFY connectionChanged)
public:
    Client(QUrl server, QString root, QObject *parent = nullptr, bool restoreAccount = true);
    Client(FileExecutor &executor, QUrl server, QString root, QObject *parent = nullptr, bool restoreAccount = true);
    bool prepareUpdate();
    void cancelUpdate();
    QStringList languageCodes() const { return interfaceLanguages().keys(); }
    QStringList languageNames() const { return interfaceLanguages().values(); }
    QString language() const { return languagePreference; }
    void retranslate();
    Q_INVOKABLE bool setLanguage(const QString &language);
    QVariantList books() const;
    QAbstractItemModel *bookModel() const;
    QVariantMap detail() const;
    bool detailVisible() const { return catalog.detailVisible(); }
    QVariantList collections() const { return catalog.collections(); }
    bool collectionsView() const { return catalog.collectionsView(); }
    int collectionId() const { return catalog.collectionId(); }
    QString collectionName() const { return catalog.collectionName(); }
    void showCollections();
    Q_INVOKABLE void showCollectionList();
    Q_INVOKABLE void openCollection(int id, const QString &name, double catalogOffset = 0, double detailOffset = 0,
                                   const QVariantMap &navigation = {});
    Q_INVOKABLE QVariantMap backFromCollection();
    Q_INVOKABLE void showDetail(int bookId);
    Q_INVOKABLE void refreshDetail();
    Q_INVOKABLE void closeDetail();
    Q_INVOKABLE void selectFile(int fileId);
    Q_INVOKABLE void downloadSelected(bool replacePdfBackup = false);
    Q_INVOKABLE void downloadMergedEdition();
    Q_INVOKABLE void openSelected(bool applyIncoming = true);
    Q_INVOKABLE void openPdfBackup();
    Q_INVOKABLE void openArchivedEdition(int index);
    Q_INVOKABLE void syncSelected();
    bool progressConflict() const { return !batch.syncing() && !conflictId.isEmpty(); }
    QString conflictDescription() const { return conflictMessage; }
    QVariantList conflictPositions() const { return positionChoices; }
    int conflictRevision() const { return positionRevision; }
    QVariantList syncBooks() const;
    QVariantMap syncSummary() const;
    QAbstractItemModel *syncModel() const;
    QString syncFilter() const { return projection.syncFilter(); }
    void setSyncFilter(const QString &value);
    Q_INVOKABLE QVariantMap syncBookDetails(const QString &key) const;
    Q_INVOKABLE void syncFile(int fileId);
    Q_INVOKABLE void inspectConflict(int fileId);
    Q_INVOKABLE void showSyncFile(int fileId);
    Q_INVOKABLE void connectForSync();
    Q_INVOKABLE void syncAll();
    Q_INVOKABLE void verifyLibrary();
    Q_INVOKABLE void cancelLibraryVerification();
    bool verifyingLibrary() const { return batch.verifying(); }
    Q_INVOKABLE void resolveProgress(bool useLocal);
    Q_INVOKABLE void dismissConflict();
    QVariantMap feedback() const;
    Q_INVOKABLE void setUiContext(const QString &context);
    QVariantMap syncBatch() const;
    Q_INVOKABLE void stopSyncAfterCurrent();
    QString localQuery() const { return libraryQuery; }
    QString localSort() const { return librarySort; }
    QString catalogQuery() const { return catalog.query(); }
    int searchLimit() const {
        return offlineOnly() || collectionId() ? Catalog::extendedQueryLimit : Catalog::catalogQueryLimit;
    }
    Q_INVOKABLE void searchDownloaded(const QString &query);
    void setLocalSort(const QString &sort);
    Q_INVOKABLE void refreshRecents();
    QVariantMap recentBook() const;
    bool historyAvailable() const { return nativeRecents.available; }
    Q_INVOKABLE void openFile(int fileId, bool applyIncoming=false);
    QString status() const { return message.text(); }
    bool busy() const { return updateLocked || working || conflictPreparing || registry.loading(); }
    bool libraryLoading() const { return registry.loading(); }
    bool authenticated() const { return session.authenticated(); }
    int page() const { return catalog.page(); }
    int catalogPageSize() const;
    int total() const { return catalog.total(); }
    int coverRevision() const { return covers.revision(); }
    Q_INVOKABLE QString coverUrl(int bookId) const { return covers.url(bookId); }
    QString server() const { return session.endpointUrl().toString(); }
    QString username() const { return session.username(); }
    QStringList accounts() const;
    bool offlineOnly() const { return catalog.localView(); }
    bool downloading() const { return bool(downloadJob); }
    bool downloadCancellable() const { return downloadJob && downloadJob->cancellable(); }
    bool canRetry() const { return !busy() && authenticated() && !std::holds_alternative<std::monostate>(retryCommand); }
    static QString storageRoot() { return RegistryStorage::storageRoot(); }
    QString downloadDirectory() const;
    bool diagnosticLogging() const { return diagnostics; }
    QString diagnosticLogPath() const;
    QString diagnosticError() const { return logError.text(); }
    void logDiagnostic(const QString &event, QJsonObject fields = {});
    bool hasSavedSession() const { return session.sessionStored(); }
    QString sessionWarning() const {
        const auto notice = session.sessionNotice();
        return notice.isEmpty() ? session.progressWarning().text() : notice.text();
    }
    Q_INVOKABLE QVariantList directories(const QString &path) const;
    Q_INVOKABLE bool setDownloadDirectory(const QString &path);
    Q_INVOKABLE bool setDiagnosticLogging(bool enabled);
    bool configure(const QString &server, const QString &username);
    Q_INVOKABLE void selectAccount(int index);
    Q_INVOKABLE void logout();
    Q_INVOKABLE void selectTab(int tab);
    void showDownloaded(bool value);
    Q_INVOKABLE void cancelDownload();
    Q_INVOKABLE void retry();
    Q_INVOKABLE void login(const QString &server, const QString &username, const QString &password);
    void startupRestoreSession();
    Q_INVOKABLE void restoreSession();
    Q_INVOKABLE void refresh(int page = 0, const QString &query = {});
    Q_INVOKABLE void download(int index);
    void open(int index, bool applyIncoming = true);
    QString localFile(int index) const;
#ifdef BOOKORBIT_TEST_HTTP
    using PresentationWork = ::PresentationWork;
    PresentationWork presentationWork() const {
        auto result=presentationCounters; result.coverDecodes=covers.decodes->load();
        projection.addModelCounters(result);
        return result;
    }
    void resetPresentationWork() const {
        presentationCounters={}; *covers.decodes=0; projection.resetModelCounters();
    }
#endif
signals:
    void diagnosticsEnabled();
    void languageChanged();
    void libraryLoadingChanged();
    void operationChanged();
    void feedbackChanged();
    void libraryChanged();
    void catalogChanged();
    void browseViewAboutToChange();
    void browseViewChanged(bool restore);
    void browseResultsAboutToChange(bool keepAnchor, int direction);
    void browseResultsChanged();
    void browseSessionReset();
    void detailChanged();
    void conflictChanged();
    void syncSummaryChanged();
    void syncFilterChanged();
    void libraryAboutToReset();
    void libraryReset();
    void syncBatchChanged();
    void connectionChanged();
    void settingsChanged();
    void coversChanged();
    void completed(const QString &operation, bool success);
private:
#if defined(BOOKORBIT_TEST_HTTP) || defined(BOOKORBIT_CHECK_ACCESS)
    friend struct ClientWorkerCheck;
#endif
    Client(FileExecutor *executor, QUrl server, QString root, QObject *parent, bool restoreAccount);
    // Standalone clients own their worker. In the app, the shared worker
    // outlives both the client and the update manager.
    std::unique_ptr<FileExecutor> ownedFiles;
    FileExecutor &files;
    DownloadRegistry registry;
    FileCancellation fileTask,recentsTask,conflictTask;
    std::function<void()> recordsReady;
    quint64 fileGeneration=0,recentsGeneration=0,conflictGeneration=0;
    bool conflictPreparing=false;
    struct FileContext { quint64 generation,account; QString id,path,profile; QJsonObject record; quint64 revision; };
    FileContext fileContext(const QString &id,const QString &path) const;
    bool acceptFileContext(const FileContext &context,const FileStamp &stamp={});
    void startFileOperation();
    using LocalFiles = QHash<int, QString>;
    friend class LibraryProjection;
    mutable LibraryProjection projection;
    bool detailPending=false;
    QVariantList lastOperation;
    void invalidateLibrary(bool data=true) { projection.invalidateLibrary(data); }
    void invalidateSync() { projection.invalidateSync(); }
    void publishDataChanges();
    void notifyOperation();
    void invalidateBook(int bookId,bool sync=true) { projection.invalidateBook(bookId,sync); }
    QJsonObject localBook(int bookId) const;
    void setSyncResult(const QString &id, const QString &profile, const UiMessage &text);
    void clearSyncResult(const QString &id);
#ifdef BOOKORBIT_TEST_HTTP
    mutable PresentationWork presentationCounters;
#endif
    bool updateLocked=false;
    UiMessage logError;
    QVariantMap syncFileStatus(const QString &id, const QString &profile,LocalFiles *files=nullptr) const;
    void prepareConflict(const QString &id, const QString &local, const QJsonObject &remote, const QString &profile,const QVariantList &prepared={},const FileStamp &proof={});
    QVariantList conflictPreview;
    FileStamp conflictStamp;
    QString conflictDigest;
    QVariantList positionChoices;
    int positionRevision = 0;
    void syncBook(QString id, PositionChoice choice = PositionChoice::Automatic);
    void startSync(const QString &id, ProgressSyncJob::Origin origin, PositionChoice choice, UiMessage text,
                   quint64 dialogGeneration);
    void finishSync(const QString &id, ProgressSyncJob::Origin origin, ProgressSyncJob::Result result);
    void verifyBook(const QString &id, UiMessage text);
    void showJobMessage(UiMessage text);
    void jobRefreshed(bool active);
    void connectBatch();
    void startBatch(SyncBatch::Kind kind);
    QString conflictId, conflictLocal, conflictMessage, conflictProfile;
    QJsonObject syncResults;
    void beginFeedback(const QString &context, int bookId=0, int fileId=0);
    QString feedbackContext="catalog", feedbackResult="success", uiContext;
    int feedbackBookId=0, feedbackFileId=0;
    bool feedbackHidden=false;
    QString libraryQuery, librarySort="recent";
    ReaderRecents nativeRecents;
    bool recentsRequested=false, recentsScheduled=false;
    bool recentsFull=false;
    QSet<int> recentsBooks;
    void refreshBookRecents(int bookId);
    void runRecents();
    QJsonObject recentFile(QJsonObject book, LocalFiles *files=nullptr) const;
    int batchBook = 0;
    bool publishingResult = false;
    QJsonObject conflictRemote;
    bool ensureNetwork();
    using Callback = std::function<void(const QJsonObject &)>;
    enum class JsonOperation { Read, Book, Collections, CatalogQuery, Login };
    void jsonRequest(JsonOperation operation, const QString &path, const QJsonObject &payload,
                     const Callback &callback, bool allowRefresh = true, const Catalog::Current &current = {});
    void publishCredentials();
    bool setCredentials(const QJsonObject &response);
    void startSessionRestore();
    void restoreSessionThen(const std::function<void()> &resume, const QString &context = "connection");
    void resetSessionRestore();
    void connectCatalog();
    void renewSession(const std::function<void()> &resume, const Catalog::Current &current = {});
    void finish(UiMessage text, bool success, const QString &operation);
    void setFeedback(UiMessage text, bool success);
    void publishResult(const QString &operation, bool success, int recentBook, bool batchEnded=false);
    void loadRecords(bool startup=false);
    void cleanupCovers();
    QJsonArray visibleItems(bool applyQuery=true) const;
    QString localFile(const QJsonObject &book, LocalFiles *files=nullptr) const;
    void downloadBook(const QJsonObject &book, bool renew = true, bool refetch = false,
                      DownloadJob::Mode mode = DownloadJob::Mode::Normal);
    void finishDownload(DownloadJob::Result result, quint64 dialogGeneration);
    enum class OpenCopy { Active, PdfBackup, Archived };
    QString pdfBackupPath(const QJsonObject &book) const;
    void openBook(const QJsonObject &book, bool applyIncoming, OpenCopy copy = OpenCopy::Active, int index = -1);
    QJsonObject selectBookFile(QJsonObject book, LocalFiles *files=nullptr) const;
    QVariantMap bookSummary(const QJsonObject &book, LocalFiles *files=nullptr) const;
    QVariantMap fileSummary(const QJsonObject &book, LocalFiles *files=nullptr) const;
    void rememberFile(const QJsonObject &book);
    bool validDownloadDirectory(const QString &path) const;
    void clearCredentials();
    void invalidateSession();
    void logEvent(const QString &event, int code = 0, int http = 0);
    BookOrbitSession session;
    CoverCache covers{files, [this](const QString &path) { return session.get(path); }};
    QString languagePreference = "system";
    QString rootDir, bookDirectory;
    DiagnosticLog diagnosticLog{rootDir};
    UiMessage message;
    std::function<void()> sessionRestoreResume;
    quint64 startupAccountGeneration = 0;
    Catalog catalog{session,registry,covers};
    void clearNavigation();
    QJsonObject fileChoices;
    QJsonArray savedAccounts;
    std::unique_ptr<DownloadJob> downloadJob;
    SyncBatch batch{session, registry};
    std::unique_ptr<ProgressSyncJob> progressJob;
    std::unique_ptr<LibraryVerificationJob> verificationJob;
    struct RetryCatalog {};
    struct RetryDownload { QJsonObject book; };
    using RetryCommand = std::variant<std::monostate, RetryCatalog, RetryDownload>;
    RetryCommand retryCommand;
    bool working = false, diagnostics = false;
};
