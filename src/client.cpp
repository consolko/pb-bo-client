#include "i18n.h"
#include "client.h"
#include "preferences.h"
#include "download_record.h"
#include "book_file.h"
#include <cmath>
#include "device.h"
#include "progress.h"
#include "sync_decision.h"
#include <QScopedValueRollback>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <algorithm>
#include <QTimer>
#include <QRegularExpression>
#include <QSet>
#include <QMap>
#include <QDateTime>
#include <memory>
#include <utility>
#include <unistd.h>

namespace {
QString fileSizeLabel(const QJsonValue &size) {
    const double bytes = size.toDouble(-1);
    if (bytes < 0 || std::floor(bytes) != bytes) return {};
    if (bytes < 1024) return QString::number(bytes, 'f', 0) + QCoreApplication::translate("BookOrbit", " B");
    if (bytes < 1024 * 1024) return QString::number(bytes / 1024, 'f', 0) + QCoreApplication::translate("BookOrbit", " KiB");
    return QString::number(bytes / (1024 * 1024), 'f', 1) + QCoreApplication::translate("BookOrbit", " MiB");
}
bool accessibleDirectory(const QString &path) {
    const QFileInfo dir(path);
    return dir.isDir() && dir.isWritable() && dir.canonicalFilePath() == path;
}
bool sameStorage(const QString &first, const QString &second) {
    const QStorageInfo a(first), b(second);
    return a.isValid() && b.isValid() && a.isReady() && b.isReady() && !a.device().isEmpty() &&
           a.device() == b.device() && a.rootPath() == b.rootPath();
}

struct FileSyncStatus {
    QString state, reason;
    bool canSync;
};

FileSyncStatus fileSyncStatus(const QJsonObject &record, const QJsonObject &progress, const QString &profile,
                              const Edition &edition, bool available) {
    const auto saved = DownloadRecord::profileState(record, DownloadRecord::Section::Status, profile);
    auto state = saved["state"].toString("unknown");
    const auto message = UiMessage::fromJson(saved.contains("message") ? saved["message"] : saved["text"]);
    auto reason = message.text();
    if (state == "pending") state = ProgressSyncJob::pendingState(message);
    if (record.value("remoteFileChanged").toBool())
        return {"file", uiMessage("the_server_file_differs_progress_sync_is_paused").text(), false};
    if (!available && !record.isEmpty())
        return {"file", QCoreApplication::translate("BookOrbit", "The local book file is missing or damaged. Download it again."), false};
    const bool pending = progress["pending"].isObject();
    if (progress["conflictRemote"].isObject() && !pending) state = "conflict";
    else if (progress["outgoing"].isObject()) state = "uncertain";
    else if (pending && (state == "synced" || state == "unknown")) {
        state = "pending";
        reason = uiMessage("the_incoming_position_has_not_been_applied_yet_sync_the_position_8547d4").text();
    }
    return {state, reason, available && state != "file" && state != "firmware" &&
                           edition.canSync(record.value("format").toString("epub"))};
}

}
Client::Client(QUrl server, QString root, QObject *parent, bool restoreAccount)
    : Client(nullptr, std::move(server), std::move(root), parent, restoreAccount) {}

Client::Client(FileExecutor &executor, QUrl server, QString root, QObject *parent, bool restoreAccount)
    : Client(&executor, std::move(server), std::move(root), parent, restoreAccount) {}

Client::Client(FileExecutor *executor, QUrl server, QString root, QObject *parent, bool restoreAccount)
    : QObject(parent), ownedFiles(executor ? nullptr : std::make_unique<FileExecutor>()),
      files(executor ? *executor : *ownedFiles),
      registry(files, [this] { return busy() || downloading(); },
               [this](const QString &event, QJsonObject data) { logDiagnostic(event, std::move(data)); }),
      projection(*this), session(server, root), rootDir(root) {
    registry.changed = [this](const QString &id, const QJsonObject &before, const QJsonObject &record, bool fileChanged) {
        if (fileChanged) projection.forgetFile(id.toInt());
        if (fileChanged || before["format"] != record["format"] || before["remoteFileChanged"] != record["remoteFileChanged"])
            syncResults.remove(id);
        const auto oldId = before.value("bookId").toInt(), newId = record.value("bookId").toInt();
        if (conflictId == id && (oldId != newId || record.value("mergedInto").toInt() > 0)) dismissConflict();
        if (oldId > 0 && newId > 0 && newId != oldId) {
            const auto book = record.value("book").toObject();
            catalog.bookMoved(oldId, book);
            if (fileChoices.value(QString::number(oldId)).toInt() == id.toInt() ||
                !fileChoices.contains(QString::number(newId))) rememberFile(book);
        }
        projection.recordChanged(id,before,record);
        if (catalog.detailBook().value("id") == record["bookId"] || catalog.detailBook().value("id")==before["bookId"]) detailPending=true;
    };
#ifdef BOOKORBIT_TEST_HTTP
    registry.recordWrite = [this] { ++presentationCounters.recordWrites; };
    registry.metadataVisit = [this] { ++presentationCounters.metadataVisits; };
#endif
    connectCatalog();
    connectBatch();
    connect(&projection,&LibraryProjection::libraryChanged,this,&Client::libraryChanged);
    connect(&projection,&LibraryProjection::syncSummaryChanged,this,&Client::syncSummaryChanged);
    connect(&projection,&LibraryProjection::libraryAboutToReset,this,&Client::libraryAboutToReset);
    connect(&projection,&LibraryProjection::libraryReset,this,&Client::libraryReset);
    connect(&covers,&CoverCache::changed,this,&Client::coversChanged);
    connect(&covers,&CoverCache::drained,this,&Client::cleanupCovers);
    connect(&covers,&CoverCache::networkUnavailable,this,[this] { logEvent("cover network unavailable"); });
    session.requestFinished = [this](const QString &path, int error, int status) { logEvent(path, error, status); };
    const bool dataDirectoryCreated = QDir().mkpath(rootDir);
    const AppPreferences preferences(rootDir);
    languagePreference = preferences.language();
    bookDirectory = preferences.downloadDirectory();
    diagnostics = preferences.diagnosticLogging();
    librarySort = preferences.localSort();
    if (!RegistryStorage::storagePath(bookDirectory)) bookDirectory.clear();
    const auto settings = readObject(rootDir+"/accounts.json");
    for (const auto value : settings["accounts"].toArray()) {
        const auto account = value.toObject();
        if (SessionCredentials::validServer(QUrl(account["server"].toString())) &&
            !account["username"].toString().isEmpty()) savedAccounts.append(account);
    }
    const int selected = settings["selected"].toInt(-1);
    if (restoreAccount && selected >= 0 && selected < savedAccounts.size()) {
        const auto account = savedAccounts[selected].toObject();
        session.selectConnection(QUrl(account["server"].toString()), account["username"].toString());
    }
    loadRecords(true);
    if (!dataDirectoryCreated)
        finish(uiMessage("could_not_create_the_app_data_folder_1_check_free_space_and_acce_fb2fd8").arg(rootDir), false, "storage");
}

void Client::connectCatalog() {
    catalog.busy = [this] { return busy(); };
    catalog.operationGeneration = [this] { return fileGeneration; };
    catalog.selectBookFile = [this](QJsonObject book) { return selectBookFile(std::move(book)); };
    catalog.restoreSession = [this](const std::function<void()> &resume) { restoreSessionThen(resume, "catalog"); };
    catalog.request = [this](Catalog::Request kind, const QString &path, const QJsonObject &data,
                             const Catalog::Callback &callback, const Catalog::Current &current) {
        const auto op = kind==Catalog::Request::Read ? JsonOperation::Read :
                        kind==Catalog::Request::Book ? JsonOperation::Book :
                        kind==Catalog::Request::Collections ? JsonOperation::Collections : JsonOperation::CatalogQuery;
        jsonRequest(op, path, data, callback, true, current);
    };
    connect(&catalog,&Catalog::browseViewAboutToChange,this,&Client::browseViewAboutToChange);
    connect(&catalog,&Catalog::browseViewChanged,this,&Client::browseViewChanged);
    connect(&catalog,&Catalog::browseResultsAboutToChange,this,&Client::browseResultsAboutToChange);
    connect(&catalog,&Catalog::browseResultsChanged,this,&Client::browseResultsChanged);
    connect(&catalog,&Catalog::browseSessionReset,this,&Client::browseSessionReset);
    connect(&catalog,&Catalog::catalogChanged,this,&Client::catalogChanged);
    connect(&catalog,&Catalog::refreshRecents,this,&Client::refreshRecents);
    connect(&catalog,&Catalog::cleanupCovers,this,&Client::cleanupCovers);
    connect(&catalog,&Catalog::unauthorized,this,&Client::clearCredentials);
    connect(&catalog,&Catalog::detailChanged,this,[this] {
        if (std::holds_alternative<RetryCatalog>(retryCommand) && !catalog.canRetry()) retryCommand = {};
        detailPending=false;
        notifyOperation(); emit detailChanged();
    });
    connect(&catalog,&Catalog::viewChanged,this,[this] {
        retryCommand = {};
        message.clear();
        invalidateLibrary();
        emit catalogChanged(); notifyOperation(); emit feedbackChanged(); publishDataChanges();
    });
    connect(&catalog,&Catalog::pageChanged,this,[this] {
        invalidateLibrary(); emit catalogChanged(); publishDataChanges();
    });
    connect(&catalog,&Catalog::started,this,[this](const UiMessage &text,int bookId,int fileId) {
        beginFeedback(bookId ? "book" : "catalog",bookId,fileId);
        if (catalog.canRetry()) retryCommand=RetryCatalog{};
        else retryCommand={};
        working=true; message=text;
        notifyOperation(); emit feedbackChanged(); publishDataChanges();
    });
    connect(&catalog,&Catalog::finished,this,[this](const UiMessage &text,bool success,const QString &operation) {
        finish(text,success,operation);
    });
    connect(&catalog,&Catalog::startupFailed,this,[this](const UiMessage &error) {
        if (!uiContext.isEmpty() && uiContext!="catalog") return;
        if (authenticated()) retryCommand=RetryCatalog{};
        else retryCommand={};
        feedbackContext="catalog";
        feedbackBookId=feedbackFileId=0;
        feedbackResult="error";
        feedbackHidden=false;
        message=error;
        notifyOperation(); emit feedbackChanged();
    });
}

void Client::startFileOperation() {
    ++fileGeneration;
    if (fileTask) fileTask->store(true);
    fileTask.reset(); working=true;
}
Client::FileContext Client::fileContext(const QString &id,const QString &path) const {
    return {fileGeneration,registry.generation(),id,path,readerProfile(),registry.record(id),registry.revision(id)};
}
bool Client::acceptFileContext(const FileContext &context,const FileStamp &stamp) {
    if (context.generation!=fileGeneration) return false;
    const auto record=registry.record(context.id);
    bool same=context.account==registry.generation() && readerProfile()==context.profile;
    for (const auto key:{"bookId","fileId","filename","format","sha256","bytes","directory"})
        same=same && record[key]==context.record[key];
    if (stamp.valid) same=same && fileStamp(context.path)==stamp;
    if (!same) {
        finish(uiMessage("the_file_profile_or_account_changed_retry_the_operation"),false,"file");
        return false;
    }
    return true;
}

bool Client::prepareUpdate() {
    if (busy() || downloading() || batch.active()) return false;
    updateLocked = true;
    covers.stop();
    notifyOperation();
    return true;
}
void Client::cancelUpdate() {
    if (!updateLocked) return;
    updateLocked = false;
    if (registry.cleanup().pending()) registry.cleanup().run();
    notifyOperation();
}

bool Client::setLanguage(const QString &language) {
    if (busy() || !AppPreferences::validLanguage(language)) return false;
    beginFeedback("settings");
    if (!AppPreferences(rootDir).saveLanguage(language)) {
        finish(uiMessage("could_not_save_the_language_setting"), false, "settings");
        return false;
    }
    languagePreference = language;
    invalidateLibrary(); invalidateSync(); detailPending=detailPending || detailVisible();
    emit languageChanged();
    if (!conflictId.isEmpty()) prepareConflict(conflictId, conflictLocal, conflictRemote, conflictProfile);
    finish(uiMessage("language_saved"), true, "settings");
    return true;
}

void Client::retranslate() {
    invalidateLibrary(); invalidateSync(); detailPending=true;
    emit feedbackChanged(); emit connectionChanged(); emit settingsChanged(); emit syncBatchChanged();
    publishDataChanges();
}

void Client::loadRecords(bool startup) {
    recordsReady={};
    resetSessionRestore();
    ++recentsGeneration;
    files.submit(this,[](const FileCancellation &) { clearProgressCaches(); return true; },[](bool,bool) {});
    if (recentsTask) recentsTask->store(true);
    recentsScheduled=false; recentsFull=false; recentsBooks.clear(); recentsRequested=false;
    session.loadSaved();
    registry.load(session.scopeDir(), [this,startup] {
        const auto account=registry.generation();
        projection.setFileSnapshot(registry.knownFiles());
        catalog.registryReady(startup);
        invalidateLibrary(); invalidateSync(); detailPending=true;
        notifyOperation(); emit libraryLoadingChanged(); publishDataChanges();
        // Queue discovery before returning to the event loop. There must be
        // no interval in which a loaded registry reports idle maintenance
        // while its first scan is still waiting for a zero-duration timer.
        if (account==registry.generation() && registry.canCleanup()) registry.cleanup().run();
        refreshRecents();
        QTimer::singleShot(0,this,[this,account] {
            if (account==registry.generation() && registry.canCleanup()) cleanupCovers();
        });
        if (auto ready=std::exchange(recordsReady,{})) ready();
    });
    if (startup) startupAccountGeneration=registry.generation();
    invalidateLibrary(); invalidateSync(); detailPending=true;
    nativeRecents={}; clearNavigation();
    fileChoices=readObject(registry.scope()+"/file-choices.json");
    covers.setScope(registry.scope());
    syncResults={};
    projection.setFileSnapshot({});
    notifyOperation(); emit libraryLoadingChanged();
}

void Client::cleanupCovers() {
    QSet<int> downloaded;
    const auto visible = catalog.visibleCoverIds();
    for (auto it=registry.records().begin(); it!=registry.records().end(); ++it) {
        const auto book = it.value().toObject()["book"].toObject();
        if (positiveId(book["id"]) && book["hasCover"] != false) downloaded.insert(book["id"].toInt());
    }
    covers.cleanup(visible,downloaded);
}

void Client::publishDataChanges() {
    projection.publish();
    if (detailPending) { detailPending=false; emit detailChanged(); }
}

void Client::notifyOperation() {
    const QVariantList state{busy(), downloading(), verifyingLibrary(), canRetry(),downloadCancellable()};
    if (state == lastOperation) return;
    lastOperation = state;
    emit operationChanged();
}


void Client::setSyncResult(const QString &id, const QString &profile, const UiMessage &text) {
    auto messages = syncResults.value(id).toObject();
    if (messages.value(profile) == text.toJson()) return;
    messages[profile] = text.toJson();
    syncResults[id] = messages;
    invalidateBook(libraryBookId(registry.record(id)),false);
    if (catalog.detailBook().value("id") == registry.record(id)["bookId"] ||
        catalog.detailBook().value("selectedFile").toObject()["id"].toInt() == id.toInt()) detailPending=true;
}

void Client::clearSyncResult(const QString &id) {
    auto messages = syncResults.value(id).toObject();
    if (messages.take(readerProfile()).isUndefined()) return;
    if (messages.isEmpty()) syncResults.remove(id);
    else syncResults[id] = messages;
    invalidateBook(libraryBookId(registry.record(id)),false);
    if (catalog.detailBook().value("id") == registry.record(id)["bookId"]) detailPending=true;
}

QString Client::localFile(int index) const {
    const auto visible = visibleItems();
    if (index < 0 || index >= visible.size()) return {};
    return localFile(visible[index].toObject());
}

QString Client::localFile(const QJsonObject &book, LocalFiles *files) const {
    const QString id = QString::number(book["selectedFile"].toObject()["id"].toInt());
    if (files && files->contains(id.toInt())) return files->value(id.toInt());
    if (files && registry.knownFiles().contains(id.toInt())) { files->insert(id.toInt(),registry.knownFiles().value(id.toInt())); return files->value(id.toInt()); }
#ifdef BOOKORBIT_TEST_HTTP
    ++presentationCounters.localFileChecks;
#endif
    const auto result=RegistryStorage::availableRecord(registry.scope(),id,registry.record(id));
    if (files) files->insert(id.toInt(), result);
    return result;
}

QString Client::downloadDirectory() const {
    if (!bookDirectory.isEmpty()) return bookDirectory;
    if (RegistryStorage::storagePath(rootDir)) return rootDir;
    const auto root = storageRoot();
    if (rootDir.startsWith(root + "/applications/"))
        return QDir(root + "/Books").exists() ? root + "/Books" : root + "/books";
    return registry.scope();
}

QString Client::diagnosticLogPath() const {
    return diagnosticLog.path();
}

QJsonObject Client::selectBookFile(QJsonObject book, LocalFiles *localFiles) const {
    auto files = bookFiles(book);
    if (files.isEmpty() && positiveId(book["selectedFile"].toObject()["id"])) {
        auto legacy = book["selectedFile"].toObject();
        if (!legacy.contains("format")) legacy["format"] = "epub";
        if (!legacy.contains("role")) legacy["role"] = "content";
        if (Edition::fromJson(legacy).contentRole() && !fileFormat(legacy).isEmpty()) files.append(legacy);
    }
    QJsonObject selected;
    if (files.isEmpty()) {
        // Keep the reason for an unusable content file, without offering sidecars as editions.
        for (const auto value : book.value("files").toArray()) {
            const auto candidate = value.toObject();
            if (Edition::fromJson(candidate).contentRole()) { selected = candidate; break; }
        }
        if (selected.isEmpty() && Edition::fromJson(book.value("selectedFile").toObject()).contentRole())
            selected = book.value("selectedFile").toObject();
    }
    book["files"] = files;
    const int preferred = fileChoices[QString::number(book["id"].toInt())].toInt();
    for (const auto value : files) {
        const auto file = value.toObject();
        if (selected.isEmpty() || file["role"] == "primary") selected = file;
        if (file["id"].toInt() == preferred) { selected = file; break; }
    }
    // An already downloaded variant is the useful default when no choice was saved.
    if (!preferred) {
        for (const auto value : files) {
            auto candidate = book;
            candidate["selectedFile"] = value;
            if (!localFile(candidate, localFiles).isEmpty()) { selected = value.toObject(); break; }
        }
    }
    book["selectedFile"] = selected;
    return book;
}

QVariantMap Client::fileSummary(const QJsonObject &book, LocalFiles *files) const {
    const auto file = book["selectedFile"].toObject();
    const auto edition = Edition::fromJson(file);
    const QString id = QString::number(edition.id.value);
    const auto profile = readerProfile();
    const auto record = registry.record(id), progress = registry.progressState(id, profile);
    const bool downloaded = !localFile(book, files).isEmpty();
    const QString localFormat = downloaded ? record.value("format").toString("epub") : QString{};
    const auto sync = fileSyncStatus(record, progress, profile, edition, downloaded);
    const auto recent = UiMessage::fromJson(syncResults[id].toObject().value(profile)).text();
    const auto reason = recent.isEmpty() || record["remoteFileChanged"].toBool() || progress["pending"].isObject()
        ? sync.reason : recent;
    return {{"fileId", edition.id.value}, {"format", edition.format.toUpper()},
        {"downloaded", downloaded}, {"readable", edition.readable(localFormat)}, {"supportsPosition", edition.supportsPosition()},
        {"canSync", sync.canSync}, {"syncState", sync.state},
        {"syncResult", reason}, {"pendingProgress", progress["pending"].isObject()},
        {"remoteFileChanged", record["remoteFileChanged"].toBool()}, {"hasConflict", progress["conflictRemote"].isObject()},
        {"supported", edition.canDownload()}, {"downloadReason", downloadMessage(edition.downloadReason).text()},
        {"needsRepair", !record.isEmpty() && !downloaded}};
}

QVariantMap Client::bookSummary(const QJsonObject &book, LocalFiles *files) const {
    QStringList localFormats, formats;
    for (const auto value : book["files"].toArray()) {
        auto variant = book;
        variant["selectedFile"] = value;
        const auto label = fileFormat(value.toObject()).toUpper();
        if (!formats.contains(label)) formats << label;
        if (!localFile(variant, files).isEmpty() && !localFormats.contains(label)) localFormats << label;
    }
    const auto readingProgress = book["readingProgress"];
    auto result = fileSummary(book, files);
    result.insert(QVariantMap{{"bookId", book["id"].toInt()}, {"title", book["title"].toString().isEmpty() ? QCoreApplication::translate("BookOrbit", "Untitled") : book["title"].toString()},
        {"readStatus", book["readStatus"].toVariant()},
        {"readingProgress", readingProgress.isDouble() && readingProgress.toDouble() >= 0 && readingProgress.toDouble() <= 100 ? readingProgress.toVariant() : QVariant{}},
        {"author", authorNames(book["authors"].toArray())}, {"seriesName", book["seriesName"].toString()},
        {"seriesIndex", book["seriesIndex"].toVariant()}, {"fileCount", book["files"].toArray().size()},
        {"localFormats", localFormats.join(", ")}, {"formats", formats.join(", ")}});
    return result;
}

void Client::beginFeedback(const QString &context,int bookId,int fileId) {
    // Entity identity is independent from the screen that initiated the action.
    // Inline downloads/opens stay in the catalog; login's initial catalog request
    // remains visible on the connection screen if that request fails.
    feedbackContext=context;
    if ((context=="book" && !detailVisible() && (uiContext=="catalog" || uiContext=="sync")) ||
        (context=="catalog" && (uiContext=="connection" || uiContext=="settings")))
        feedbackContext=uiContext;
    feedbackBookId=bookId; feedbackFileId=fileId;
    feedbackResult="running"; feedbackHidden=false; message.clear();
    emit feedbackChanged();
}

QVariantMap Client::feedback() const {
    return {{"text",feedbackHidden ? QString{} : message.text()},{"context",feedbackContext},
        {"queryTooLong", message.code == "catalog_query_too_long" || message.code == "search_query_too_long"},
        {"result",feedbackResult},{"bookId",feedbackBookId},{"fileId",feedbackFileId}};
}

void Client::setUiContext(const QString &context) {
    if (uiContext==context) return;
    const bool hide=!uiContext.isEmpty() && feedbackResult=="success" && !feedbackHidden;
    if (!uiContext.isEmpty() && (progressJob || downloadJob || conflictPreparing)) dismissConflict();
    uiContext=context;
    if (hide) { feedbackHidden=true; emit feedbackChanged(); }
}

QVariantMap Client::syncBatch() const { return batch.status(); }
void Client::stopSyncAfterCurrent() { batch.stopAfterCurrent(); }

void Client::searchDownloaded(const QString &query) {
    if (busy()) return;
    if (query.size() > Catalog::extendedQueryLimit) {
        retryCommand = {};
        beginFeedback("catalog");
        finish(uiMessage("search_query_too_long").arg(Catalog::extendedQueryLimit), false, "catalog");
        return;
    }
    if (message.code == "search_query_too_long") {
        setFeedback({}, true);
        emit feedbackChanged();
    }
    if (libraryQuery==query) return;
    libraryQuery=query; invalidateLibrary(false); publishDataChanges();
}

void Client::setLocalSort(const QString &sort) {
    if (busy() || !AppPreferences::validLocalSort(sort)) return;
    beginFeedback("catalog");
    if (!AppPreferences(rootDir).saveLocalSort(sort)) {
        finish(uiMessage("could_not_save_the_book_order"),false,"settings"); return;
    }
    if (librarySort!=sort) {
        librarySort=sort; projection.invalidateOrder();
    }
    feedbackResult="success"; emit feedbackChanged(); publishDataChanges();
}

void Client::refreshRecents() {
    const auto profile=readerProfile();
    if (!conflictId.isEmpty() && conflictProfile != profile) dismissConflict();
    if (nativeRecents.profile!=profile) {
        nativeRecents={}; nativeRecents.profile=profile;
        invalidateLibrary(); invalidateSync(); detailPending=detailPending || detailVisible(); publishDataChanges();
    }
    recentsFull=true; recentsRequested=true; runRecents();
}
void Client::refreshBookRecents(int bookId) {
    if (nativeRecents.profile!=readerProfile()) { refreshRecents(); return; }
    recentsBooks.insert(bookId); recentsRequested=true; runRecents();
}
void Client::runRecents() {
    if (!recentsRequested || busy() || recentsScheduled) return;
    const bool full=std::exchange(recentsFull,false);
    const auto books=std::exchange(recentsBooks,{});
    recentsScheduled=true; recentsRequested=false;
    QStringList ids;
    if (full) ids=registry.records().keys(); else for (int bookId:books) ids.append(registry.index().value(bookId));
    ids.removeDuplicates();
    const auto generation=++recentsGeneration,account=registry.generation(),revision=registry.revision();
    const auto profile=readerProfile();
    recentsTask=files.submit(this,[ids,records=registry.records(),scope=registry.scope()](const FileCancellation &cancel) {
        struct Metadata { LocalFiles files; QStringList paths,affectedPaths; QHash<QString,int> owners; } result;
        for (const auto &id:ids) {
            const auto record=records.value(id).toObject();
            if (fileCancelled(cancel)) return result;
            const auto path=RegistryStorage::availableRecord(scope,id,record);
            result.files[id.toInt()]=path;
            const auto known=RegistryStorage::recordPath(scope,id,record);
            if (!known.isEmpty()) { result.affectedPaths.append(known); result.owners[known]=libraryBookId(record); }
            if (!path.isEmpty() && readableFormat(fileFormat(recordedEdition(record)))) result.paths << path;
        }
        result.paths.removeDuplicates(); return result;
    },[this,generation,account,revision,profile,full,books](auto metadata,bool cancelled) {
        if (generation!=recentsGeneration) return;
        if (cancelled || account!=registry.generation() || profile!=readerProfile() || busy() || revision!=registry.revision()) {
            recentsScheduled=false; recentsFull=recentsFull || full; recentsBooks.unite(books); recentsRequested=true; runRecents(); return;
        }
        const auto paths=metadata.paths,affectedPaths=metadata.affectedPaths; const auto owners=metadata.owners;
        recentsTask=files.submit(this,readerRecentsTask(paths,profile),
            [this,generation,account,revision,profile,full,books,affectedPaths,owners,metadata](ReaderRecents result,bool cancelled) {
                if (generation!=recentsGeneration) return;
                recentsScheduled=false;
                if (!cancelled && account==registry.generation() && profile==readerProfile() && !busy() && revision==registry.revision()) {
                    for (auto it=metadata.files.begin();it!=metadata.files.end();++it) {
                        const int id=it.key(); const auto path=it.value();
                        if (projection.updateFile(id,path)) invalidateBook(libraryBookId(registry.record(QString::number(id))));
                        registry.setKnownFile(id,path);
                    }
                    const bool availabilityChanged=nativeRecents.available!=result.available;
                    for (const auto &path:affectedPaths) {
                        const auto a=nativeRecents.files.value(path),b=result.files.value(path);
                        if (a.bookId!=b.bookId || a.openTime!=b.openTime || nativeRecents.files.contains(path)!=result.files.contains(path)) invalidateBook(owners.value(path),false);
                    }
                    if (full || !result.available || availabilityChanged) nativeRecents=std::move(result);
                    else for (const auto &path:affectedPaths) {
                        nativeRecents.files.remove(path);
                        if (result.files.contains(path)) nativeRecents.files[path]=result.files.value(path);
                    }
                    if (availabilityChanged) { invalidateLibrary(); invalidateSync(); }
                    if (detailVisible() && projection.bookChanged(catalog.detailBook()["id"].toInt())) detailPending=true;
                    publishDataChanges();
                } else {
                    recentsFull=recentsFull || full; recentsBooks.unite(books); recentsRequested=true;
                }
                runRecents();
        });
    });
}

QJsonObject Client::recentFile(QJsonObject book, LocalFiles *files) const {
    QJsonObject best; qint64 latest=0;
    const int preferred=fileChoices[QString::number(book["id"].toInt())].toInt();
    for (const auto value:book["files"].toArray()) {
        const auto file=value.toObject(); book["selectedFile"]=file;
        if (!readableFormat(fileFormat(file))) continue;
        const QString path=localFile(book, files);
        const qint64 time=nativeRecents.available && !path.isEmpty() ? nativeRecents.files.value(path).openTime : 0;
        const int id=file["id"].toInt(),old=best["id"].toInt();
        if (time>0 && (time>latest || (time==latest && ((id==preferred && old!=preferred) ||
            (old!=preferred && id!=preferred && id<old))))) { best=file; latest=time; }
    }
    book["selectedFile"]=best; book["nativeOpenTime"]=double(latest);
    return book;
}

void Client::openFile(int fileId,bool applyIncoming) {
    if (busy()) return;
    const auto record=registry.record(QString::number(fileId));
    if (record.isEmpty()) return;
    openBook(recordedBook(record), applyIncoming);
}

QVariantMap Client::recentBook() const { return projection.recentBook(); }
QVariantList Client::books() const { return projection.books(); }
QAbstractItemModel *Client::bookModel() const { return projection.bookModel(); }
QVariantList Client::syncBooks() const { return projection.syncBooks(); }
QAbstractItemModel *Client::syncModel() const { return projection.syncModel(); }
QVariantMap Client::syncBookDetails(const QString &key) const { return projection.syncBookDetails(key); }
QVariantMap Client::syncSummary() const { return projection.syncSummary(); }
QJsonArray Client::visibleItems(bool applyQuery) const { return projection.visibleItems(applyQuery); }
void Client::setSyncFilter(const QString &value) {
    if (projection.setSyncFilter(value)) emit syncFilterChanged();
}

QVariantMap Client::syncFileStatus(const QString &id, const QString &profile,LocalFiles *files) const {
    const auto record=registry.record(id), progress=registry.progressState(id,profile);
    const auto saved=DownloadRecord::profileState(record,DownloadRecord::Section::Status,profile);
    const auto book=recordedBook(record);
    const bool available=!localFile(book,files).isEmpty();
    auto [state,reason,canSync]=fileSyncStatus(record,progress,profile,Edition::fromJson(book["selectedFile"].toObject()),available);
    const QMap<QString,QString> labels{
        {"synced",QCoreApplication::translate("BookOrbit", "Synced")},{"conflict",QCoreApplication::translate("BookOrbit", "Positions differ")},{"reader",QCoreApplication::translate("BookOrbit", "Close the reader")},
        {"reader_unknown",QCoreApplication::translate("BookOrbit", "Could not check the reader")},{"network",QCoreApplication::translate("BookOrbit", "Waiting for network")},
        {"firmware",uiMessage("native_position_saving_is_unavailable_for_this_firmware").text()},
        {"pending",QCoreApplication::translate("BookOrbit", "Position not applied yet")},{"uncertain",QCoreApplication::translate("BookOrbit", "Result needs verification")},
        {"unknown",QCoreApplication::translate("BookOrbit", "Not checked yet")},{"auth",QCoreApplication::translate("BookOrbit", "Sign in to BookOrbit")},{"file",QCoreApplication::translate("BookOrbit", "Check the book file")},
        {"position",QCoreApplication::translate("BookOrbit", "Could not match the position")},{"error",QCoreApplication::translate("BookOrbit", "Could not sync")}};
    if (!labels.contains(state)) state="unknown";
    if (state=="network") reason=QCoreApplication::translate("BookOrbit", "Connect to a network and retry sync");
    if (state=="unknown") reason=QCoreApplication::translate("BookOrbit", "Sync can update the reading position on this PocketBook or in BookOrbit.");
    const auto at=QDateTime::fromString(saved["at"].toString(),Qt::ISODate).toLocalTime();
    return {{"fileId",id.toInt()},{"filename",book["selectedFile"].toObject()["filename"].toString(record["filename"].toString())},
        {"format",record["format"].toString("epub").toUpper()},{"sizeLabel",fileSizeLabel(record["bytes"])},
        {"state",state},{"label",labels[state]},{"reason",reason},{"available",available},{"canSync",canSync},
        {"checkedAt",at.isValid() ? at.toString("dd.MM.yyyy HH:mm") : QString{}}};
}


void Client::syncFile(int fileId) {
    if (busy() || publishingResult || !registry.records().contains(QString::number(fileId))) return;
    dismissConflict(); syncBook(QString::number(fileId));
}

void Client::showSyncFile(int fileId) {
    if (busy() || !registry.records().contains(QString::number(fileId))) return;
    catalog.showSyncFile(recordedBook(registry.record(QString::number(fileId))));
}

void Client::connectForSync() {
    if (busy()) return;
    beginFeedback("sync");
    if (ensureNetwork()) { feedbackResult="success"; message =uiMessage("network_connected_retry_sync_now"); emit feedbackChanged(); }
}

void Client::prepareConflict(const QString &id,const QString &local,const QJsonObject &remote,const QString &profile,const QVariantList &prepared,const FileStamp &proof) {
    const bool different=conflictId!=id || conflictLocal!=local || conflictRemote!=remote || conflictProfile!=profile;
    conflictId=id; conflictLocal=local; conflictRemote=remote; conflictProfile=profile;
    const auto record=registry.record(id);
    const auto book=recordedBook(record);
    conflictMessage=book["title"].toString();
    const QString path=localFile(book);
    if (conflictTask) conflictTask->store(true);
    const auto generation=++conflictGeneration,account=registry.generation();
    conflictPreparing=true; positionChoices.clear();
    if (different) { ++positionRevision; conflictPreview.clear(); conflictStamp={}; conflictDigest.clear(); }
    notifyOperation(); emit conflictChanged();
    auto done=[this,id,local,remote,profile,record,path,generation,account](const std::pair<QVariantList,FileStamp> &result,bool cancelled) {
        if (generation!=conflictGeneration) return;
        conflictPreparing=false; conflictTask.reset();
        if (cancelled || account != registry.generation() || profile != readerProfile()) {
            dismissConflict();
            return;
        }
        if (conflictId==id && conflictLocal==local &&
            conflictRemote==remote && registry.record(id)["sha256"]==record["sha256"] &&
            registry.progressState(id,profile)==DownloadRecord::profileState(record,DownloadRecord::Section::Progress,profile) &&
            fileStamp(path)==result.second) {
            const bool other=hasPageNumber(remote) || hasOtherCoordinates(remote);
            conflictPreview=result.first; conflictStamp=result.second; conflictDigest=record["sha256"].toString();
            positionChoices=result.first;
            for (auto &choice:positionChoices) {
                auto context=choice.toMap(); const bool useLocal=context.take("local").toBool(),valid=context.take("valid").toBool();
                const double percentage=context.take("percentageValue").toDouble(); const bool empty=context.take("empty").toBool();
                context["local"]=useLocal;
                context["source"]=useLocal ? QCoreApplication::translate("BookOrbit", "On this PocketBook") : QCoreApplication::translate("BookOrbit", "In BookOrbit");
                context["percentage"]=valid ? QCoreApplication::translate("BookOrbit", "About %1% of the book").arg(QLocale().toString(percentage,'f',1)) : empty ? QCoreApplication::translate("BookOrbit", "No position saved yet") : QCoreApplication::translate("BookOrbit", "The position does not match this book");
                context["canUse"]=valid && !(useLocal && other) && !record["remoteFileChanged"].toBool();
                context["notice"]=useLocal && other ? QCoreApplication::translate("BookOrbit", "Upload stopped to preserve other server position data.") : QString{};
                choice=context;
            }
        }
        notifyOperation(); emit conflictChanged();
        if (!busy() && recentsRequested) runRecents();
        if (!busy() && registry.cleanup().pending()) registry.cleanup().run();
    };
    if (!prepared.isEmpty()) done({prepared,proof},false);
    else if (!different && !conflictPreview.isEmpty() && fileStamp(path)==conflictStamp && conflictDigest==record["sha256"].toString()) done({conflictPreview,conflictStamp},false);
    else conflictTask=files.submit(this,[path,local,remote,record](const FileCancellation &cancel) {
        QVariantList choices;
        const auto before=fileStamp(path);
        for (bool useLocal:{true,false}) {
            QVariantMap context; double percentage=0;
            const auto cfi=useLocal ? local : remote["cfi"].toString();
            const bool valid=!fileCancelled(cancel) && bookPosition(path,cfi,&percentage,nullptr,&context);
            context["local"]=useLocal; context["valid"]=valid; context["percentageValue"]=percentage; context["empty"]=cfi.isEmpty();
            choices.append(context);
        }
        const bool same=before.valid && cachedDigest(path,cancel)==record["sha256"].toString().toLatin1() && fileStamp(path)==before;
        if (!same) for (auto &choice:choices) {
            auto context=choice.toMap(); context["valid"]=false; context.remove("chapter"); context.remove("excerpt"); choice=context;
        }
        return std::make_pair(choices,before);
    },done);
}
void Client::inspectConflict(int fileId) {
    if (busy()) return;
    const QString id=QString::number(fileId);
    const auto progress=registry.progressState(id,readerProfile());
    if (!progress["conflictRemote"].isObject()) return;
    prepareConflict(id,progress["conflictLocal"].toString(),progress["conflictRemote"].toObject(),progress["profile"].toString());
}

QVariantMap Client::detail() const {
    if (catalog.detailBook().isEmpty()) return {};
    auto result = catalog.detailBook().toVariantMap();
    result["hasPdfBackup"] = !pdfBackupPath(catalog.detailBook()).isEmpty();
    const auto summary = bookSummary(catalog.detailBook());
    for (auto it = summary.begin(); it != summary.end(); ++it) result[it.key()] = it.value();
    const auto selectedId = QString::number(summary.value("fileId").toInt());
    const auto activeRecord = registry.record(selectedId);
    const auto target = activeRecord.value("mergedInto");
    const auto bookId = catalog.detailBook().value("id");
    result["mergedEdition"] = positiveId(target) && activeRecord.value("remoteFileChanged").toBool() &&
        (activeRecord.value("bookId") == bookId || target == bookId);
    QVariantList archived;
    const auto editions = activeRecord.value("archivedEditions").toArray();
    for (int i = 0; i < editions.size() && activeRecord.value("bookId") == bookId; ++i) {
        const auto older = editions.at(i).toObject();
        const auto format = older.value("format").toString("epub");
        if (readableFormat(format) && !RegistryStorage::availableRecord(registry.scope(), selectedId, older).isEmpty())
            archived.append(QVariantMap{{"index", i}, {"bookId", older.value("bookId").toInt()}, {"format", format.toUpper()}});
    }
    result["archivedEditions"] = archived;
    result["notice"] = catalog.detailMessage().text();
    QVariantList files;
    for (const auto value : catalog.detailBook()["files"].toArray()) {
        auto book = catalog.detailBook();
        book["selectedFile"] = value;
        auto file = value.toObject().toVariantMap();
        const auto info = fileSummary(book);
        for (const auto key : {"downloaded", "readable", "supported", "supportsPosition", "downloadReason", "needsRepair", "remoteFileChanged", "syncResult"}) file[key] = info[key];
        file["format"] = fileFormat(value.toObject()).toUpper();
        file["sizeLabel"] = fileSizeLabel(value.toObject()["sizeBytes"]);
        files.append(file);
    }
    QVariantList localEditions;
    const bool canReadSelected = summary.value("downloaded").toBool() && summary.value("readable").toBool();
    if (!summary.value("supported").toBool() && !canReadSelected) {
        for (const auto &id : registry.index().value(catalog.detailBook().value("id").toInt())) {
            const auto record = registry.record(id);
            const auto format = record.value("format").toString("epub");
            if (!readableFormat(format) || RegistryStorage::availableRecord(registry.scope(), id, record).isEmpty()) continue;
            const auto filename = recordedEdition(record).value("filename").toString();
            localEditions.append(QVariantMap{{"fileId", id.toInt()}, {"format", format.toUpper()}, {"filename", filename}});
        }
    }
    result["localEditions"] = localEditions;
    result["files"] = files;
    return result;
}

void Client::rememberFile(const QJsonObject &book) {
    const auto file = book["selectedFile"].toObject();
    if (!positiveId(book["id"]) || !positiveId(file["id"])) return;
    auto choices = fileChoices;
    choices[QString::number(book["id"].toInt())] = file["id"];
    if (choices != fileChoices && writeObject(registry.scope()+"/file-choices.json", choices)) {
        fileChoices = choices; invalidateBook(book["id"].toInt(),false);
    }
}

void Client::showDetail(int bookId) {
    if (busy() || bookId <= 0) return;
    for (const auto value : visibleItems(false)) {
        const auto book = value.toObject();
        if (book["id"].toInt() != bookId) continue;
        QJsonObject saved;
        for (const auto &id:registry.index().value(bookId)) {
            const auto candidate = registry.record(id)["book"].toObject();
            if (candidate["id"].toInt()==bookId && candidate["detailed"].toBool()) {
                saved = candidate;
                break;
            }
        }
        const auto *download = std::get_if<RetryDownload>(&retryCommand);
        catalog.showDetail(book,saved,download && download->book.value("id").toInt()==bookId);
        return;
    }
}

void Client::refreshDetail() { catalog.refreshDetail(); }
void Client::closeDetail() {
    if (detailVisible() && (progressJob || downloadJob || conflictPreparing)) dismissConflict();
    catalog.closeDetail();
}

void Client::selectFile(int fileId) {
    if (!catalog.selectFile(fileId)) return;
    if (feedbackContext=="book" && feedbackFileId!=fileId && feedbackResult=="success") feedbackHidden=true;
    rememberFile(catalog.detailBook());
    emit detailChanged(); emit feedbackChanged(); publishDataChanges();
}

void Client::downloadSelected(bool replacePdfBackup) {
    if (busy() || catalog.detailBook().isEmpty()) return;
    if (!authenticated()) { finish(uiMessage("sign_in_to_download"), false, "download"); return; }
    downloadBook(catalog.detailBook(), true, false, replacePdfBackup ?
                 DownloadJob::Mode::ReplacePdfBackup : DownloadJob::Mode::Normal);
}

void Client::downloadMergedEdition() {
    if (busy() || catalog.detailBook().isEmpty()) return;
    if (!authenticated()) { finish(uiMessage("sign_in_to_download"), false, "download"); return; }
    downloadBook(catalog.detailBook(), true, true, DownloadJob::Mode::SeparateEdition);
}

void Client::openSelected(bool applyIncoming) {
    if (!busy() && !catalog.detailBook().isEmpty()) openBook(catalog.detailBook(), applyIncoming);
}

QString Client::pdfBackupPath(const QJsonObject &book) const {
    const auto id = QString::number(book.value("selectedFile").toObject().value("id").toInt());
    const auto record = registry.record(id);
    const auto backup = record.value("previousPdf").toObject();
    if (record.value("bookId") != book.value("id") || record.value("format") != "pdf" ||
        backup.value("format") != "pdf") return {};
    const auto path = RegistryStorage::availableRecord(registry.scope(), id, backup);
    return path == registry.recordFile(id, record) ? QString{} : path;
}

void Client::openPdfBackup() {
    if (!busy() && !catalog.detailBook().isEmpty()) openBook(catalog.detailBook(), false, OpenCopy::PdfBackup);
}

void Client::openArchivedEdition(int index) {
    if (!busy() && !catalog.detailBook().isEmpty()) openBook(catalog.detailBook(), false, OpenCopy::Archived, index);
}

void Client::syncSelected() {
    if (busy() || publishingResult || catalog.detailBook().isEmpty()) return;
    dismissConflict();
    syncBook(QString::number(catalog.detailBook()["selectedFile"].toObject()["id"].toInt()));
}

void Client::clearNavigation() {
    libraryQuery.clear();
    retryCommand = {};
    catalog.clearNavigation();
}

void Client::selectTab(int tab) { catalog.selectTab(tab); }
void Client::showDownloaded(bool value) { catalog.showDownloaded(value); }
void Client::showCollections() { catalog.showCollections(); }
void Client::showCollectionList() { catalog.showCollectionList(); }
void Client::openCollection(int id, const QString &name, double catalogOffset, double detailOffset,
                            const QVariantMap &navigation) {
    catalog.openCollection(id, name, catalogOffset, detailOffset, navigation);
}
QVariantMap Client::backFromCollection() { return catalog.backFromCollection(); }

void Client::finish(UiMessage text, bool success, const QString &operation) {
    if (!success && std::holds_alternative<RetryCatalog>(retryCommand) && catalog.failDetail(text)) detailPending = true;
    if (!success && feedbackFileId > 0) setSyncResult(QString::number(feedbackFileId), readerProfile(), text);
    logEvent(operation, success ? 0 : 1);
    setFeedback(std::move(text), success);
    publishResult(operation, success, operation == "download" || operation == "open" ? feedbackBookId : 0);
}

void Client::setFeedback(UiMessage text, bool success) {
    message = std::move(text);
    feedbackResult = success ? "success" : "error";
    feedbackHidden = false;
}

void Client::publishResult(const QString &operation, bool success, int recentBook, bool batchEnded) {
    ++fileGeneration;
    if (fileTask) fileTask->store(true);
    fileTask.reset();
    working = false;
    if (success) retryCommand = {};
    {
        // Observers see idle state before completion, but cannot recursively
        // start another sync while this operation's models are being published.
        QScopedValueRollback publishing(publishingResult, true);
        if (recentBook > 0) refreshBookRecents(recentBook);
        else if (recentsRequested) runRecents();
        notifyOperation();
        emit feedbackChanged();
        if (batchEnded) emit syncBatchChanged();
        publishDataChanges();
    }
    QPointer<Client> self(this);
    emit completed(operation, success);
    if (self && !busy() && registry.cleanup().pending()) registry.cleanup().run();
}

void Client::publishCredentials() {
    logEvent(hasSavedSession() ? "session saved" : "session save failed");
    emit connectionChanged(); notifyOperation();
}

bool Client::setCredentials(const QJsonObject &response) {
    if (session.acceptLogin(response)) {
        publishCredentials();
        return true;
    }
    invalidateSession();
    finish(uiMessage("the_server_response_contains_no_valid_session"), false, "login");
    return false;
}

void Client::invalidateSession() {
    registry.invalidateAccount();
    resetSessionRestore();
    covers.stop();
    clearCredentials();
}

void Client::clearCredentials() {
    session.clearCredentials();
    emit connectionChanged(); notifyOperation();
}

void Client::startupRestoreSession() {
    if (registry.generation() != startupAccountGeneration || authenticated() || !session.canRefresh() ||
        session.refreshing() || !networkConnected()) return;
    startSessionRestore();
}

void Client::restoreSession() {
    if (authenticated()) return;
    restoreSessionThen([this] { refresh(); });
}

void Client::restoreSessionThen(const std::function<void()> &resume, const QString &context) {
    if (registry.loading()) { recordsReady=[this,resume,context] { restoreSessionThen(resume,context); }; return; }
    if (busy()) return;
    if (authenticated()) { resume(); return; }
    if (!session.canRefresh()) return;
    beginFeedback(context);
    working = true;
    message = uiMessage("restoring_session");
    notifyOperation(); emit feedbackChanged();
    if (session.refreshing()) {
        sessionRestoreResume = resume;
    } else if (ensureNetwork()) {
        sessionRestoreResume = resume;
        startSessionRestore();
    }
}

void Client::resetSessionRestore() {
    sessionRestoreResume = {};
    session.cancelRefresh();
    catalog.cancelStartup();
}

void Client::startSessionRestore() {
    const auto account = registry.generation();
    session.refresh([this,account](const BookOrbitSession::JsonResult &result) {
        if (account != registry.generation() || result.cancelled) return;
        auto resume = std::exchange(sessionRestoreResume, {});
        if (result.ok()) publishCredentials();
        else if (result.credentialsRejected) { emit connectionChanged(); notifyOperation(); }
        if (account != registry.generation()) return;
        if (!result.ok()) {
            if (resume) finish(result.message, false, "/api/v1/auth/refresh");
            return;
        }
        session.checkProgressSupport([this, account, resume = std::move(resume)](UiMessage) {
            emit connectionChanged();
            if (account != registry.generation()) return;
            if (!resume) catalog.sessionRestored();
            else {
                working = false;
                resume();
                notifyOperation();
            }
        });
    });
}

void Client::renewSession(const std::function<void()> &resume, const Catalog::Current &current) {
    covers.stop();
    message = uiMessage("refreshing_session");
    notifyOperation(); emit feedbackChanged();
    if (!ensureNetwork()) return;
    const auto account = registry.generation();
    const auto generation = fileGeneration;
    session.refresh([this,account,generation,resume,current](const BookOrbitSession::JsonResult &result) {
        if (account != registry.generation() || result.cancelled) return;
        if (generation != fileGeneration) {
            // The caller cancelled its operation while the server rotated the credentials.
            if (result.ok() || result.credentialsRejected) { emit connectionChanged(); notifyOperation(); }
            return;
        }
        if (current && !current()) {
            // A card can close while the shared session is rotating tokens.
            if (result.ok() || result.credentialsRejected) { emit connectionChanged(); notifyOperation(); }
            resume(); // The request guard completes the closed card without publishing its error.
            return;
        }
        if (result.ok()) publishCredentials();
        else if (result.credentialsRejected) invalidateSession();
        if (!result.ok()) {
            finish(result.message, false, "/api/v1/auth/refresh");
        } else if (account == registry.generation() && generation == fileGeneration) {
            covers.fetch(catalog.items());
            resume();
        }
    });
}

bool Client::ensureNetwork() {
    if (connectNetwork()) return true;
    finish(uiMessage("wi_fi_is_disconnected_connect_to_a_network_and_try_again"), false, "network");
    return false;
}

void Client::jsonRequest(JsonOperation operation, const QString &path, const QJsonObject &payload,
                         const Callback &callback, bool allowRefresh, const Catalog::Current &current) {
    if (current && !current()) { callback({}); return; }
    if (!ensureNetwork()) return;
    using Shape = BookOrbitSession::JsonShape;
    const auto shape = operation == JsonOperation::Collections ? Shape::Array : Shape::Object;
    const bool get = operation == JsonOperation::Read || operation == JsonOperation::Book ||
                     operation == JsonOperation::Collections;
    const auto generation = fileGeneration, account = registry.generation();
    session.jsonRequest(path, payload, get, shape,
        [this,operation,path,payload,callback,allowRefresh,generation,account,current](const BookOrbitSession::JsonResult &result) {
        if (generation != fileGeneration || account != registry.generation()) return;
        if (current && !current()) { callback({}); return; }
        if (result.httpStatus == 401 && allowRefresh && operation != JsonOperation::Login && session.canRefresh()) {
            renewSession([this,operation,path,payload,callback,current] {
                jsonRequest(operation,path,payload,callback,false,current);
            }, current);
            return;
        }
        if (operation == JsonOperation::Book && result.httpStatus == 404 && result.mergedBookId > 0) {
            catalog.resolveMerge(result.mergedBookId, files, current);
            return;
        }
        if (!result.ok()) {
            if (result.httpStatus == 401) invalidateSession();
            finish(result.message, false, path);
            return;
        }
        callback(result.object);
    });
}

void Client::login(const QString &address, const QString &username, const QString &password) {
    if (busy()) return;
    beginFeedback("connection");
    const QString normalized = SessionCredentials::normalizeAddress(address);
    const QUrl url(normalized, QUrl::StrictMode);
    if (SessionCredentials::validServer(url) && url == session.endpointUrl() && password.isEmpty() && username == session.username() && session.canRefresh()) {
        restoreSession(); return;
    }
    const QString secret = password;
    if (!SessionCredentials::validServer(url) || username.trimmed().isEmpty() || secret.isEmpty()) {
        finish(uiMessage("enter_an_https_address_username_and_password"), false, "login");
        return;
    }
    if (!configure(normalized, username)) return;
    recordsReady=[this,username,secret] {
        retryCommand = {};
        feedbackResult="running";
        working = true;
        message = uiMessage("connecting");
        notifyOperation(); emit feedbackChanged();
        jsonRequest(JsonOperation::Login, "/api/v1/auth/login", {{"username", username}, {"password", secret},
                                        {"clientKind", "native"}, {"deviceLabel", "PocketBook prototype"}},
            [this](const QJsonObject &response) {
                const auto account = registry.generation();
                if (!setCredentials(response) || account != registry.generation()) return;
                session.checkProgressSupport([this, account](UiMessage) {
                    emit connectionChanged();
                    if (account != registry.generation()) return;
                    working = false;
                    refresh();
                });
            });
    };
}

void Client::refresh(int targetPage, const QString &query) { catalog.refresh(targetPage, query); }

void Client::download(int index) {
    if (busy()) return;
    const auto visible = visibleItems();
    if (index < 0 || index >= visible.size()) return;
    if (!authenticated()) { finish(uiMessage("sign_in_to_download"), false, "download"); return; }
    downloadBook(visible[index].toObject());
}

void Client::downloadBook(const QJsonObject &book, bool renew, bool refetch, DownloadJob::Mode mode) {
    if (busy() || downloadJob) return;
    startFileOperation();
    beginFeedback("book",book["id"].toInt(),book["selectedFile"].toObject()["id"].toInt());
    if (mode == DownloadJob::Mode::SeparateEdition) retryCommand = {};
    else retryCommand = RetryDownload{book};
    downloadJob = std::make_unique<DownloadJob>(session,files,registry,this);
    downloadJob->current = [this,generation=fileGeneration] { return generation==fileGeneration; };
    downloadJob->changed = [this](DownloadJob::Phase phase, UiMessage text) {
        if (phase==DownloadJob::Phase::Refreshing) covers.stop();
        message=std::move(text);
        notifyOperation(); emit feedbackChanged();
    };
    downloadJob->diagnostic = [this](const QString &event,QJsonObject fields) {
        logDiagnostic(event,std::move(fields));
    };
    downloadJob->refreshed = [this](bool active) { jobRefreshed(active); };
    downloadJob->completed = [this, dialogGeneration = conflictGeneration](DownloadJob::Result result) {
        // Detach before publishing so listeners may start the next download.
        downloadJob.release()->deleteLater();
        finishDownload(std::move(result), dialogGeneration);
    };
    downloadJob->start(book,downloadDirectory(),renew,refetch,mode);
}

void Client::finishDownload(DownloadJob::Result result, quint64 dialogGeneration) {
    if (result.unauthorized) invalidateSession();
    if (result.cancelled) {
        retryCommand={};
        registry.cleanup().run();
    }
    if (result.success) {
        const auto file=result.book.value("selectedFile").toObject();
        const auto id=QString::number(file["id"].toInt());
        clearSyncResult(id);
        rememberFile(result.book);
        if (!result.unchanged) {
            registry.cleanup().run(result.path);
            const auto format=fileFormat(file);
            if (readableFormat(format)) scanBook(result.path);
            if (result.first && syncFormat(format)) {
                startSync(id, ProgressSyncJob::Origin::FirstDownload, PositionChoice::Automatic,
                          uiMessage("syncing_progress"), dialogGeneration);
                return;
            }
        }
    }
    finish(std::move(result.message),result.success,"download");
}

void Client::open(int index, bool applyIncoming) {
    if (busy()) return;
    const auto visible = visibleItems();
    if (index < 0 || index >= visible.size()) return;
    openBook(visible[index].toObject(), applyIncoming);
}

void Client::openBook(const QJsonObject &book, bool applyIncoming, OpenCopy copy, int index) {
    beginFeedback("book",book["id"].toInt(),book["selectedFile"].toObject()["id"].toInt());
    const QString id = QString::number(book["selectedFile"].toObject()["id"].toInt());
    const auto active = registry.record(id);
    const bool backup = copy != OpenCopy::Active;
    const bool archived = copy == OpenCopy::Archived;
    const auto editions = active.value("archivedEditions").toArray();
    const auto saved = archived ? (index >= 0 && index < editions.size() ? editions.at(index).toObject() : QJsonObject{})
                                : active.value("previousPdf").toObject();
    const auto unavailable = archived ? uiMessage("old_edition_unavailable") : uiMessage("pdf_backup_unavailable");
    const auto path = archived ? RegistryStorage::availableRecord(registry.scope(), id, saved) :
                      backup ? pdfBackupPath(book) : localFile(book);
    if (path.isEmpty()) {
        if (backup) {
            detailPending = true;
            finish(unavailable, false, "open");
            return;
        }
        const int id=book["selectedFile"].toObject()["id"].toInt();
        projection.forgetFile(id); invalidateBook(book["id"].toInt());
        detailPending=detailPending || detailVisible(); finish(uiMessage("download_the_book_first"), false, "open"); return;
    }
    const QString localFormat = (backup ? saved : active).value("format").toString("epub");
    if (!readableFormat(localFormat)) {
        finish(uiMessage("file_downloaded_opening_this_format_from_the_app_is_not_supported_yet"), false, "open"); return;
    }
    startFileOperation();
    message =uiMessage("checking_the_book_file"); notifyOperation(); emit feedbackChanged();
    const auto context=fileContext(id,path);
    fileTask=files.submit(this,[path,backup](const FileCancellation &cancel) {
        const auto stamp=fileStamp(path);
        const auto digest=backup ? digestFile(path,cancel) : cachedDigest(path,cancel);
        return std::make_pair(digest,stamp);
    },[this,book,applyIncoming,path,id,context,backup,saved,unavailable](const auto &result,bool cancelled) {
        if (!acceptFileContext(context,result.second) || cancelled) return;
        if (backup) {
            if (registry.revision(id) != context.revision || context.record.value("bookId") != book.value("id") ||
                RegistryStorage::availableRecord(registry.scope(), id, saved) != path ||
                result.first != saved.value("sha256").toString().toLatin1()) {
                detailPending = true;
                finish(unavailable, false, "open");
                return;
            }
        } else if (result.first.isEmpty()) {
            finish(uiMessage("book_read_failed_retry"), false, "open");
            return;
        } else if (result.first != context.record["sha256"].toString().toLatin1()) {
            auto record = registry.record(id);
            record["invalid"] = true;
            if (!registry.saveRecord(id, record)) registry.storeRecord(id, record);
            finish(uiMessage("the_book_file_has_changed_download_it_again"), false, "open"); return;
        }
        if (!readerBookIndexed(path)) {
            scanBook(path);
            finish(uiMessage("the_book_is_not_registered_in_the_library_yet_wait_and_tap_read_again"), false, "open");
            return;
        }
        const auto sync = registry.progressState(id, readerProfile());
        const auto pending = sync["pending"].toObject();
        if (applyIncoming && !pending.isEmpty()) {
            finish(uiMessage("the_incoming_position_has_not_been_applied_yet_sync_the_position_8547d4"),false,"open");
            return;
        }

        const bool ok = openReader(path);
        if (ok && !backup) rememberFile(book);
        finish(ok ? uiMessage("opening_in_the_built_in_reader") : uiMessage("could_not_start_the_reader"), ok, "open");
    });
}

QStringList Client::accounts() const {
    QStringList result;
    for (auto value : savedAccounts) {
        const auto account = value.toObject();
        result << account["username"].toString()+" · "+account["server"].toString();
    }
    return result;
}

int Client::catalogPageSize() const { return Catalog::pageSize; }

bool Client::validDownloadDirectory(const QString &path) const {
    static const QRegularExpression accountFolder("^[0-9a-f]{24}(?:/|$)");
    return RegistryStorage::storagePath(path) && accessibleDirectory(path) && sameStorage(registry.scope(),path) &&
           !accountFolder.match(QDir(rootDir).relativeFilePath(path)).hasMatch();
}

bool Client::setDownloadDirectory(const QString &path) {
    if (busy()) return false;
    beginFeedback("settings");
    if (!validDownloadDirectory(path)) {
        finish(uiMessage("choose_an_accessible_folder_in_internal_storage_outside_system_folders"), false, "settings"); return false;
    }
    UiMessage error;
    if (!AppPreferences(rootDir).saveDownloadDirectory(path, &error)) {
        logDiagnostic("folder save failed",{{"reason",error.code}});
        finish(uiMessage("could_not_save_the_folder_1").arg(error), false, "settings"); return false;
    }
    bookDirectory = path; emit settingsChanged();
    logEvent("folder saved");
    finish(uiMessage("folder_saved_previously_downloaded_books_have_stayed_where_they_were"), true, "settings");
    return true;
}

bool Client::setDiagnosticLogging(bool enabled) {
    if (busy()) return false;
    beginFeedback("settings");
    if(!enabled) logEvent("diagnostics disabled");
    diagnostics = enabled; emit settingsChanged();
    if(enabled) { logEvent("diagnostics enabled"); emit diagnosticsEnabled(); }
    UiMessage error;
    if (!AppPreferences(rootDir).saveDiagnosticLogging(enabled, &error)) {
        finish((enabled ? uiMessage("logging_is_enabled_until_the_app_closes_could_not_save_the_setting_1") : uiMessage("logging_is_disabled_could_not_save_the_setting_1")).arg(error),
               false, "settings"); return false;
    }
    finish(enabled ? uiMessage("diagnostic_logging_enabled") : uiMessage("diagnostic_logging_disabled"), true, "settings");
    return true;
}

void Client::logEvent(const QString &event, int code, int http) {
    logDiagnostic(event,{{"error",code},{"http",http}});
}
void Client::logDiagnostic(const QString &event, QJsonObject fields) {
    if (!diagnostics) return;
    const auto error = diagnosticLog.append(event, fields) ? UiMessage{} : uiMessage("diagnostic_log_failed");
    if (logError == error) return;
    logError = error;
    // A settings observer can close the updater. Don't re-enter an OTA
    // transition while it is recording a diagnostic event.
    QMetaObject::invokeMethod(this, &Client::settingsChanged, Qt::QueuedConnection);
}

QVariantList Client::directories(const QString &path) const {
    QVariantList result;
    if (!validDownloadDirectory(path)) return result;
    for (const auto &entry : QDir(path).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name | QDir::IgnoreCase)) {
        const QString child = entry.absoluteFilePath();
        if (validDownloadDirectory(child))
            result.append(QVariantMap{{"name", entry.fileName()}, {"path", child}});
    }
    return result;
}

bool Client::configure(const QString &address, const QString &name) {
    if (busy()) return false;
    beginFeedback("connection");
    const QString normalized = SessionCredentials::normalizeAddress(address);
    const QUrl url(normalized, QUrl::StrictMode);
    if (!SessionCredentials::validServer(url) || name.trimmed().isEmpty() || name.size() > 200) {
        finish(uiMessage("enter_an_https_address_and_username"), false, "settings");
        return false;
    }
    QJsonObject account{{"server", url.toString()}, {"username", name}};
    auto next = savedAccounts;
    int selected = -1;
    for (int i=0; i<next.size(); ++i) {
        const auto entry = next[i].toObject();
        if (entry["server"] == account["server"] && entry["username"] == name) { selected = i; break; }
    }
    if (selected < 0) { selected = next.size(); next.append(account); }
    else next[selected] = account;
    UiMessage error;
    if (!writeObject(rootDir+"/accounts.json", {{"accounts", next}, {"selected", selected}}, &error)) {
        logDiagnostic("account save failed",{{"reason",error.code}});
        finish(uiMessage("could_not_save_the_connection_1").arg(error), false, "settings"); return false;
    }
    dismissConflict();
    covers.stop();
    retryCommand = {}; savedAccounts = next;
    session.selectConnection(url, name);
    loadRecords();
    emit connectionChanged(); emit catalogChanged(); emit settingsChanged();
    finish(uiMessage("connection_saved_downloaded_books_are_available_without_signing_in"), true, "settings");
    return true;
}

void Client::selectAccount(int index) {
    if (busy() || index < 0 || index >= savedAccounts.size()) return;
    const auto account = savedAccounts[index].toObject();
    configure(account["server"].toString(), account["username"].toString());
}

void Client::logout() {
    if (busy()) return;
    registry.invalidateAccount();
    resetSessionRestore();
    beginFeedback("connection");
    covers.stop();
    const bool hadCredential=session.canRefresh();
    const auto account=registry.generation(), generation=fileGeneration;
    const bool cleared=session.logout([this,hadCredential] {
        retryCommand = {};
        clearNavigation();
        invalidateLibrary(); invalidateSync(); detailPending=true;
        emit connectionChanged(); emit catalogChanged(); notifyOperation(); publishDataChanges();
        cleanupCovers();
        logEvent("local logout");
        if (!hadCredential) return false;
        working = true; message = uiMessage("signing_out");
        notifyOperation(); emit feedbackChanged();
        return ensureNetwork();
    }, [this,account,generation,hadCredential](const BookOrbitSession::JsonResult &result) {
        if (generation!=fileGeneration || account!=registry.generation()) return;
        if (!hadCredential) {
            finish(uiMessage("signed_out_on_this_device_downloaded_books_were_kept"), true, "logout");
        } else if (result.ok()) {
            finish(uiMessage("session_revoked_downloaded_books_were_kept"), true, "logout");
        } else {
            finish(uiMessage("signed_out_on_this_device_server_session_revocation_was_not_confirmed"),
                   false, "/api/v1/auth/logout");
        }
    });
    if (!cleared) finish(session.sessionNotice(), false, "logout");
}

QJsonObject Client::localBook(int bookId) const {
    QJsonObject merged; QJsonArray variants;
    for (const auto &id:registry.index().value(bookId)) {
        const auto record=registry.record(id);
        if (libraryBookId(record)!=bookId) continue;
        const auto book=recordedBook(record);
        const auto file = book["selectedFile"].toObject();
        if (merged.isEmpty() || book["detailed"].toBool()) merged=book;
        variants.append(file);
    }
    if (!merged.isEmpty()) merged["files"]=variants;
    return merged;
}


void Client::cancelDownload() {
    if (downloadJob) downloadJob->cancel();
}

void Client::retry() {
    if (!canRetry()) return;
    // Starting an operation replaces retryCommand. Keep its arguments alive for the call.
    const auto command = retryCommand;
    if (std::holds_alternative<RetryCatalog>(command)) catalog.retry();
    else if (const auto *download = std::get_if<RetryDownload>(&command)) downloadBook(download->book, true, true);
}

void Client::dismissConflict() {
    ++conflictGeneration;
    if (conflictTask) conflictTask->store(true);
    conflictTask.reset(); conflictPreparing=false; notifyOperation();
    if (conflictId.isEmpty() && conflictMessage.isEmpty() && positionChoices.isEmpty()) return;
    conflictId.clear(); conflictProfile.clear(); conflictLocal.clear(); conflictRemote={}; conflictMessage.clear();
    positionChoices.clear();
    conflictPreview.clear(); conflictStamp={}; conflictDigest.clear();
    emit conflictChanged();
}

void Client::connectBatch() {
    batch.summary = [this] { return syncSummary(); };
    batch.changed = [this] { emit syncBatchChanged(); };
    batch.startFile = [this](SyncBatch::Kind kind, const QString &id, UiMessage text) {
        if (kind == SyncBatch::Kind::Verification) verifyBook(id, std::move(text));
        else startSync(id, ProgressSyncJob::Origin::Batch, PositionChoice::Automatic, std::move(text), conflictGeneration);
    };
    batch.betweenFiles = [this] {
        if (batch.syncing() && batchBook > 0) refreshBookRecents(batchBook);
        notifyOperation();
        emit feedbackChanged();
        publishDataChanges();
    };
    batch.completed = [this](SyncBatch::Kind kind, UiMessage text, bool success) {
        const bool sync = kind == SyncBatch::Kind::Positions;
        if (sync) emit conflictChanged();
        setFeedback(std::move(text), success);
        publishResult(sync ? "sync" : "verify", success, sync ? batchBook : 0, sync);
    };
}

void Client::startBatch(SyncBatch::Kind kind) {
    if (busy() || publishingResult) return;
    working = true;
    batchBook = 0;
    beginFeedback(kind == SyncBatch::Kind::Positions ? "sync" : "settings");
    dismissConflict();
    covers.stop();
    retryCommand = {};
    batch.start(kind);
}

void Client::syncAll() { startBatch(SyncBatch::Kind::Positions); }
void Client::verifyLibrary() { startBatch(SyncBatch::Kind::Verification); }

void Client::cancelLibraryVerification() {
    batch.cancelVerification();
    if (verificationJob) verificationJob->cancel();
}

void Client::verifyBook(const QString &id, UiMessage text) {
    startFileOperation();
    verificationJob = std::make_unique<LibraryVerificationJob>(session, files, registry, this);
    verificationJob->current = [this, generation = fileGeneration] { return generation == fileGeneration; };
    verificationJob->changed = [this](UiMessage text) { showJobMessage(std::move(text)); };
    verificationJob->refreshed = [this](bool active) { jobRefreshed(active); };
    verificationJob->logEvent = [this](const QString &event, int code, int http) { logEvent(event, code, http); };
    verificationJob->completed = [this, id, profile = readerProfile()](LibraryVerificationJob::Result result) {
        verificationJob.release()->deleteLater();
        if (result.unauthorized) invalidateSession();
        using Outcome = LibraryVerificationJob::Outcome;
        using File = SyncBatch::FileResult;
        const auto status = !result.fileCurrent ? File::Stale :
            result.outcome == Outcome::Cancelled ? File::Cancelled :
            result.outcome == Outcome::Match ? File::Success :
            result.outcome == Outcome::Different ? File::Different : File::Error;
        if (status != File::Stale && status != File::Cancelled) setSyncResult(id, profile, result.message);
        setFeedback(std::move(result.message), status == File::Success);
        logEvent(status == File::Different ? "verify-different" : "verify", status == File::Success ? 0 : 1);
        batch.fileFinished(status);
    };
    const auto generation = fileGeneration;
    showJobMessage(std::move(text));
    // A listener can cancel while the initial message is being published.
    if (generation == fileGeneration && verificationJob) verificationJob->start(id);
}

void Client::jobRefreshed(bool active) {
    if (active) {
        publishCredentials();
        covers.fetch(catalog.items());
    } else {
        emit connectionChanged();
        notifyOperation();
    }
}

void Client::showJobMessage(UiMessage text) {
    const auto generation = fileGeneration;
    message = std::move(text);
    notifyOperation();
    if (generation == fileGeneration) emit feedbackChanged();
}

void Client::resolveProgress(bool useLocal) {
    if (!busy() && !publishingResult && !conflictId.isEmpty())
        syncBook(conflictId, useLocal ? PositionChoice::Reader : PositionChoice::BookOrbit);
}

void Client::syncBook(QString id, PositionChoice choice) {
    if (busy() || publishingResult) return;
    working = true;
    const auto dialogGeneration = conflictGeneration;
    beginFeedback(detailVisible() ? "book" : "sync", registry.record(id)["bookId"].toInt(), id.toInt());
    startSync(id, ProgressSyncJob::Origin::User, choice, uiMessage("syncing_progress"), dialogGeneration);
}

void Client::startSync(const QString &id, ProgressSyncJob::Origin origin, PositionChoice choice, UiMessage text,
                       quint64 dialogGeneration) {
    startFileOperation();
    retryCommand = {};
    covers.stop();
    ProgressSyncJob::Request request{id, origin, choice, {}};
    if (choice != PositionChoice::Automatic && id == conflictId)
        request.displayed = ProgressSyncJob::Conflict{conflictLocal, conflictProfile, conflictRemote, conflictStamp, {}};
    progressJob = std::make_unique<ProgressSyncJob>(session, files, registry, this);
    progressJob->current = [this, generation = fileGeneration] { return generation == fileGeneration; };
    progressJob->dialogCurrent = [this, dialogGeneration] { return dialogGeneration == conflictGeneration; };
    progressJob->diagnostic = [this](const QString &event, QJsonObject data) { logDiagnostic(event, std::move(data)); };
    progressJob->changed = [this](UiMessage text) { showJobMessage(std::move(text)); };
    progressJob->refreshed = [this] { jobRefreshed(true); };
#ifdef BOOKORBIT_TEST_HTTP
    progressJob->preparing = [this](SyncDecision action) {
        if (action == SyncDecision::Upload) ++presentationCounters.uploadPreparations;
        else if (action == SyncDecision::ApplyRemote) ++presentationCounters.remotePreparations;
        else ++presentationCounters.conflictPreviews;
    };
#endif
    progressJob->completed = [this, id, origin, warning = session.progressWarning()](ProgressSyncJob::Result result) {
        auto *job = progressJob.release();
        job->deleteLater();
        if (!job->dialogCurrent()) result.conflict.reset();
        finishSync(id, origin, std::move(result));
        if (warning != session.progressWarning()) emit connectionChanged();
    };
    showJobMessage(std::move(text));
    progressJob->start(std::move(request));
}

void Client::finishSync(const QString &id, ProgressSyncJob::Origin origin, ProgressSyncJob::Result result) {
    if (result.unauthorized) invalidateSession();
    const int bookId = result.fileCurrent ? libraryBookId(registry.record(id)) : 0;
    if (result.outcome == ProgressSyncJob::Outcome::FileChanged) {
        projection.forgetFile(id.toInt());
        invalidateBook(bookId);
        detailPending = detailPending || detailVisible();
    }
    if (!result.metadata.isEmpty()) {
        auto update = [&result](QJsonObject book) {
            const auto &fields = result.metadata;
            if (fields.contains("readingProgress")) book["readingProgress"] = fields["readingProgress"];
            const auto status = fields["readStatus"];
            if (status.isObject()) book["readStatus"] = DownloadRecord::update(book.value("readStatus").toObject(), status.toObject());
            else if (!status.isUndefined()) book["readStatus"] = status;
            return book;
        };
        if (catalog.updateProgress(bookId, update)) detailPending = true;
        invalidateBook(bookId, false);
        dismissConflict();
    }
    if (result.conflict) {
        const auto &conflict = *result.conflict;
        prepareConflict(id, conflict.local, conflict.remote, conflict.profile, conflict.previews, conflict.stamp);
    }
    if (result.fileCurrent && result.outcome != ProgressSyncJob::Outcome::NoRemoteProgress)
        setSyncResult(id, result.profile, result.message);
    const bool success = result.success();
    setFeedback(std::move(result.message), success);
    logEvent("progress", success ? 0 : 1);
    if (origin == ProgressSyncJob::Origin::Batch) {
        batchBook = bookId;
        using File = SyncBatch::FileResult;
        batch.fileFinished(!result.fileCurrent ? File::Stale : success ? File::Success : File::Error);
        return;
    }
    // A committed book remains available even when restoration failed.
    const bool downloaded = origin == ProgressSyncJob::Origin::FirstDownload;
    publishResult(downloaded ? "download" : "progress", downloaded || success, bookId);
}
