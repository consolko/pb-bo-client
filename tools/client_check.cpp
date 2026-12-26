// Executes the real Client against the local fixture; never launches the reader.
#include "client.h"
#include "device.h"
#include "progress.h"
#include "check_wait.h"
#include "worker_gate.h"
#include <QCoreApplication>
#ifdef BOOKORBIT_DESKTOP_CHECK
#include <QGuiApplication>
#endif
#include <QEventLoop>
#include <QTimer>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QSemaphore>
#include <QSslCertificate>
#include <QUuid>
#include <cstdio>
#include <cstdlib>

#ifdef BOOKORBIT_PDF_STORAGE_CHECK
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
static std::atomic_bool failPdfSync{false};
static QString pdfStorageScope;
static qint64 pdfStorageBytes = 0;
extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd) {
    if (failPdfSync.load()) {
        struct stat info{};
        const auto path = QFileInfo("/proc/self/fd/" + QString::number(fd)).symLinkTarget();
        if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_size == pdfStorageBytes &&
            QFileInfo(path).absolutePath() == pdfStorageScope && failPdfSync.exchange(false)) {
            errno = ENOSPC;
            return -1;
        }
    }
    return __real_fsync(fd);
}
#endif

bool networkAvailable = true;
int networkConnectCalls = 0;
bool connectNetwork() { ++networkConnectCalls; return networkAvailable; }
bool networkConnected() { return networkAvailable; }
QString fakePosition;
bool fakeCompleted=false;
QString fakeProfile="default";
QString readerProfile() { return fakeProfile; }
bool readerPosition(const QString &, QString *position, bool *completed) {
    *position=fakePosition;
    if (completed) *completed=fakeCompleted;
    return true;
}
bool historyReadable=true;
QMap<QString,ReaderRecent> fakeRecents;
std::function<ReaderRecents(const FileCancellation &)> readerRecentsTask(const QStringList &,const QString &profile) {
    const ReaderRecents snapshot{profile,historyReadable,fakeRecents};
    return [snapshot](const FileCancellation &) { return snapshot; };
}
QString appliedCfi;
bool applyAllowed=true;
UiMessage saveReaderPosition(const QString &, const QString &expected, const PreparedReaderPosition &prepared, const QString &profile) {
    if (!applyAllowed) return uiMessage("could_not_confirm_that_the_position_was_saved_retry_sync");
    if (expected!=fakePosition || profile!=fakeProfile) return uiMessage("the_reader_position_or_profile_has_changed_retry_sync");
    if (!prepared.coordinate || prepared.native.isEmpty()) return uiMessage("the_position_does_not_match_this_book");
    if (!prepared.estimate) return uiMessage("the_position_was_recognized_but_the_book_percentage_could_not_be_b70578");
    appliedCfi=prepared.cfi; fakePosition=prepared.native; return {};
}
bool opened = false, indexed = true;
QString scanned;
std::function<void()> afterScan;
QString openedReaderPath;
bool openReader(const QString &path) { opened = true; openedReaderPath = path; return true; }
void scanBook(const QString &path) { scanned = path; if (afterScan) afterScan(); }
bool readerBookIndexed(const QString &) { return indexed; }
ReaderFileState fakeReader = ReaderFileState::Closed;
QString blockedPath;
ReaderFileState readerFileState(const QString &path) { return path==blockedPath ? ReaderFileState::Open : fakeReader; }
void require(bool value, const char *label) {
    if (!value) { std::fprintf(stderr, "FAIL: %s\n", label); std::exit(1); }
    std::printf("PASS: %s\n", label); std::fflush(stdout);
}
bool wait(Client &client, const std::function<void()> &action) {
    bool done = false;
    const bool ok = waitForClient(client, action, &done);
    require(done, "operation completed within timeout");
    return ok;
}
QByteArray contents(const QString &path) { QFile f(path); require(f.open(QIODevice::ReadOnly), "read test file"); return f.readAll(); }
void write(const QString &path, const QByteArray &data) { QFile f(path); require(f.open(QIODevice::WriteOnly) && f.write(data) == data.size(), "write test data"); }
int requests(const QString &root, const QString &route) {
    return QJsonDocument::fromJson(contents(root+"/requests.json")).object()[route].toInt();
}
static QList<QList<int>> progressPutFiles(const QString &root) {
    QList<QList<int>> result;
    const auto path = root + "/progress-writes.json";
    if (QFile::exists(path)) {
        for (const auto &body : QJsonDocument::fromJson(contents(path)).array()) {
            QList<int> ids;
            for (const auto &entry : body.toObject()["writes"].toArray())
                ids.append(entry.toObject()["fileId"].toInt());
            result.append(ids);
        }
    }
    require(result.size() == requests(root, "PUT /api/v1/reading-progress"), "every progress PUT has a captured body");
    return result;
}
static int progressWrites(const QString &root, int id) {
    int count = 0;
    for (const auto &ids : progressPutFiles(root)) count += ids.count(id);
    return count;
}
bool waitingForRefresh(const QString &fault) {
    return waitUntil([&] {
        QFile state(fault);
        return state.open(QIODevice::ReadOnly) && state.readAll() == "refresh_waiting";
    });
}
int rssKiB() {
    QFile status("/proc/self/status");
    if (!status.open(QIODevice::ReadOnly)) return -1;
    for (const auto &line : status.readAll().split('\n'))
        if (line.startsWith("VmRSS:")) return line.mid(6).trimmed().split(' ').first().toInt();
    return -1;
}

#include "book_file_check.h"
#include "catalog_313_check.h"

// Files 101 and 102 have the same confirmed baseline at paragraph 62.
static void checkStoppedBatch(Client &client, const QString &root, const QString &fault) {
    require(wait(client, [&] { client.download(2); }) && waitForRecents(client),
            "download a third book for a mixed sync batch");
    const auto scope = ClientWorkerCheck::scope(client);
    const auto path = [&](int id) { return scope + "/records/" + QString::number(id) + ".json"; };
    for (const auto &id : {"102", "103"}) {
        auto record = ClientWorkerCheck::record(client, id);
        record.remove("syncStatus");
        require(ClientWorkerCheck::save(client, id, record), "start with an unchecked edition and preserve its baseline");
    }
    ClientWorkerCheck::publish(client);
    require(client.syncModel()->rowCount() == 3 && client.syncSummary()["waiting"].toInt() == 2,
            "the model exposes the two waiting books before the batch");
    const auto untouched = contents(path(103));
    const auto thirdStamp = fileStamp(path(103));
    const auto order = [&] { return QJsonDocument::fromJson(contents(root + "/request-order.json")).array(); };
    const auto requestStart = order().size();
    const auto first = ClientWorkerCheck::record(client, "101")["progress"].toObject();
    const auto title = ClientWorkerCheck::record(client, "102")["book"].toObject()["title"].toString();
    const auto checkingSecond = uiMessage("checking_file_1_of_2_3").arg(2).arg(3).arg(title).text();
    const auto stopped = uiMessage("1_files_completed_2_of_3_books_synced_4_of_5_needs_attention_6_waiting_7")
        .arg(uiMessage("sync_stopped_by_user")).arg(2).arg(3).arg(1).arg(3).arg(1).arg(1).text();
    const auto previousApplied = appliedCfi;
    const QString local = "pbr:/webkit?##epubcfi(/6/2!/4/10/1)";
    fakePosition = local;
    write(fault, "progress_other"); // Only the first GET moves the remote side to 82.
    bool requested = false, modal = false;
    QList<int> counts;
    QStringList terminal;
    QObject observer;
    QObject::connect(&client, &Client::conflictChanged, &observer, [&] {
        modal = modal || client.progressConflict() || !client.conflictPositions().isEmpty();
    });
    QObject::connect(&client, &Client::feedbackChanged, &observer, [&] {
        if (!requested && client.status() == checkingSecond) {
            requested = true;
            client.stopSyncAfterCurrent();
        }
        if (client.status() == stopped) terminal.append("status");
    });
    QObject::connect(&client, &Client::syncBatchChanged, &observer, [&] {
        const auto batch = client.syncBatch();
        const int count = batch["completed"].toInt();
        if (counts.isEmpty() || counts.last() != count) counts.append(count);
        if (!batch["running"].toBool()) terminal.append("batch");
    });
    QObject::connect(&client, &Client::syncSummaryChanged, &observer, [&] {
        if (!client.syncBatch()["running"].toBool() && !terminal.contains("completed")) {
            require(client.syncBookDetails("book:1")["state"] == "conflict" &&
                    client.syncBookDetails("book:2")["state"] == "synced" &&
                    client.syncBookDetails("book:3")["state"] == "unknown",
                    "the published model distinguishes conflict, confirmed upload and untouched file");
            terminal.append("model");
        }
    });
    QObject::connect(&client, &Client::completed, &observer, [&](const QString &operation, bool success) {
        require(operation == "sync" && !success && !client.busy() && client.status() == stopped,
                "the stopped batch reports one terminal sync result after becoming idle");
        terminal.append("completed");
    });
    require(!wait(client, [&] { client.syncAll(); }) && waitForRecents(client) && requested &&
            !modal && !client.progressConflict() && terminal == QStringList{"status", "batch", "model", "completed"},
            "stop finishes the active upload and publishes status, counters and model before one completion without a dialog");
    const auto batch = client.syncBatch(), summary = client.syncSummary();
    require(counts == QList<int>{0, 1, 2} && !batch["running"].toBool() && batch["stopRequested"].toBool() &&
            batch["completed"].toInt() == 2 && batch["total"].toInt() == 3 && summary["total"].toInt() == 3 &&
            summary["attention"].toInt() == 1 && summary["synced"].toInt() == 1 && summary["waiting"].toInt() == 1,
            "two files finished and each book contributes to exactly one summary group");
    const auto conflict = readObject(path(101)), uploaded = readObject(path(102));
    const auto pending = conflict["progress"].toObject(), confirmed = uploaded["progress"].toObject();
    require(conflict["syncStatus"].toObject()["state"] == "conflict" &&
            pending["conflictLocal"] == nativeCfi(local) && pending["conflictRemote"].toObject()["cfi"] == "epubcfi(/6/2!/4/82/1)" &&
            pending["localBase"] == first["localBase"] && pending["remoteBase"] == first["remoteBase"] &&
            uploaded["syncStatus"].toObject()["state"] == "synced" && !confirmed.contains("outgoing") &&
            confirmed["localBase"] == nativeCfi(local) && confirmed["remoteBase"].toObject()["cfi"] == nativeCfi(local) &&
            fakePosition == local && appliedCfi == previousApplied,
            "the first record keeps both conflicting positions and the second advances only its confirmed baseline");
    QStringList progress;
    const auto requestsAfter = order();
    for (auto i = requestStart; i < requestsAfter.size(); ++i)
        if (requestsAfter.at(i).toString().contains("/api/v1/reading-progress")) progress.append(requestsAfter.at(i).toString());
    require(progress == QStringList{"GET /api/v1/reading-progress?fileId=101", "GET /api/v1/reading-progress?fileId=102",
                                    "PUT /api/v1/reading-progress", "GET /api/v1/reading-progress?fileId=102"} &&
            progressPutFiles(root).last() == QList<int>{102} &&
            contents(path(103)) == untouched && fileStamp(path(103)) == thirdStamp &&
            ClientWorkerCheck::record(client, "103") == QJsonDocument::fromJson(untouched).object(),
            "the sole PUT is confirmed before stopping and no request or record write touches the third file");
}

static void checkVerificationCancellation(Client &client, const QString &root) {
    const auto directory = ClientWorkerCheck::scope(client) + "/records/";
    const auto first = contents(directory + "101.json"), second = contents(directory + "102.json");
    const auto downloads = [&](int id) { return requests(root, QString("GET /api/v1/books/files/%1/download").arg(id)); };
    const int firstGets = downloads(101), secondGets = downloads(102);
    const auto report = [](int matching, const UiMessage &heading = uiMessage("verification_cancelled")) {
        return uiMessage("1_files_2_matching_3_different_4_errors_5_unchecked_6_see_book_d_4bf1b3")
            .arg(heading).arg(2).arg(matching).arg(0).arg(0).arg(2 - matching).text();
    };
    QStringList results;
    QObject observer;
    QObject::connect(&client, &Client::completed, &observer, [&](const QString &operation, bool success) {
        require(operation == "verify" && !success && !client.verifyingLibrary() && !client.busy(),
                "interrupted verification emits only an idle, unsuccessful verification result");
        results.append(client.status());
    });
    {
        bool requested = false;
        QStringList published;
        QObject early;
        QObject::connect(&client, &Client::operationChanged, &early, [&] {
            if (requested || !client.verifyingLibrary()) return;
            requested = true;
            client.cancelLibraryVerification();
        });
        QObject::connect(&client, &Client::feedbackChanged, &early, [&] {
            if (requested || client.verifyingLibrary()) published.append(client.status());
        });
        QObject::connect(&client, &Client::completed, &early, [&] { published.append("completed"); });
        require(!wait(client, [&] { client.verifyLibrary(); }) && requested &&
                results == QStringList{report(0)} && published == QStringList{report(0), "completed"} &&
                downloads(101) == firstGets && downloads(102) == secondGets,
                "cancellation from operationChanged publishes only the cancelled report before completion");
        results.clear();
    }
    // Let the hash finish without dispatching its queued GUI callback. A stale
    // digest must not start a download or advance the verification counters.
    auto &files = ClientWorkerCheck::executor(client);
    QSemaphore hashed;
    bool drained = false;
    client.verifyLibrary();
    files.submit(&client, [&](const FileCancellation &) { hashed.release(); return true; },
                 [&](bool, bool) { drained = true; });
    require(hashed.tryAcquire(1, 10000) && client.verifyingLibrary() && client.busy(),
            "hold the local digest result before GUI acceptance");
    client.cancelLibraryVerification();
    require(waitUntil([&] { return drained && !client.busy(); }) && results == QStringList{report(0)} &&
            downloads(101) == firstGets && downloads(102) == secondGets,
            "cancelling the queued digest leaves both files unchecked without any download or late completion");
    bool between = false;
    QObject::connect(&client, &Client::feedbackChanged, &observer, [&] {
        if (!between && client.verifyingLibrary() && client.status() == uiMessage("the_local_file_matches_bookorbit").text()) {
            between = true;
            client.cancelLibraryVerification();
        }
    });
    require(!wait(client, [&] { client.verifyLibrary(); }) && between && results == QStringList{report(0), report(1)} &&
            downloads(101) == firstGets + 1 && downloads(102) == secondGets &&
            contents(directory + "101.json") == first && contents(directory + "102.json") == second,
            "between files cancellation counts the finished match once and leaves the next file untouched");
#ifdef BOOKORBIT_DESKTOP_CHECK
    results.clear();
    const auto originalProfile = fakeProfile;
    bool switched = false;
    QObject::connect(&client, &Client::feedbackChanged, &observer, [&] {
        if (!switched && client.verifyingLibrary() && client.status() == uiMessage("the_local_file_matches_bookorbit").text()) {
            switched = true;
            fakeProfile = "changed-between-verification-files";
        }
    });
    const auto changed = report(1, uiMessage("the_file_profile_or_account_changed_retry_the_operation"));
    require(!wait(client, [&] { client.verifyLibrary(); }) && switched && results == QStringList{changed} &&
            downloads(101) == firstGets + 2 && downloads(102) == secondGets &&
            contents(directory + "101.json") == first && contents(directory + "102.json") == second,
            "a profile change between files reports one match and one unchecked file without starting the next download");
    fakeProfile = originalProfile;
#endif
}

static void checkCatalogPersistence(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto data = root + "/catalog-persistence";
    Client client(endpoint, data, nullptr, false);
    write(fault, "");
    require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }) && client.total() == 3,
            "open an isolated catalog for partial metadata writes");
    const auto records = ClientWorkerCheck::scope(client) + "/records/";
    for (int fileId : {101, 203, 999}) {
        const int bookId = fileId == 999 ? 999 : 1;
        const QJsonObject selected{{"id", fileId}, {"format", "epub"}, {"role", "content"}};
        const QJsonObject book{{"id", bookId}, {"selectedFile", selected}, {"readingProgress", 15}};
        const QJsonObject record{{"fileId", fileId}, {"bookId", bookId}, {"book", book}, {"bytes", 1},
                                 {"sha256", QString(64, 'a')}, {"format", "epub"}};
        require(ClientWorkerCheck::save(client, QString::number(fileId), record), "seed an offline edition");
    }
    const auto unrelated = contents(records + "999.json");
    const auto path = records + "203.json";
    const auto block = [&] {
        require(QFile::rename(path, path + ".held") && QDir().mkdir(path), "block replacement of only the second record");
        client.resetPresentationWork();
    };
    const auto restore = [&] {
        require(QDir().rmdir(path) && QFile::rename(path + ".held", path), "allow the second record to be saved again");
        client.resetPresentationWork();
    };
    const auto book = [&](const QString &id) { return ClientWorkerCheck::record(client, id).value("book").toObject(); };
    const auto warning = uiMessage("details_received_but_not_saved_for_offline_use").text();
    write(fault, "features");
    block();
    require(!wait(client, [&] { client.refresh(); }) && client.canRetry() && client.status() == warning &&
            client.total() == 23 && client.books().value(0).toMap()["readingProgress"].toDouble() == 37.5 &&
            book("101")["readingProgress"].toDouble() == 37.5 && book("203")["readingProgress"].toInt() == 15 &&
            client.presentationWork().metadataVisits == 2,
            "a page stays visible and reports a partial offline save without touching unrelated books");
    restore();
    require(wait(client, [&] { client.retry(); }) && client.presentationWork().recordWrites == 1 &&
            book("203")["readingProgress"].toDouble() == 37.5, "page retry saves only the failed edition");

    auto other = ClientWorkerCheck::record(client, "203");
    auto metadata = book("203");
    metadata["readingProgress"] = 82;
    other["book"] = metadata;
    require(ClientWorkerCheck::save(client, "203", other), "seed a distinct saved percentage for the second edition");
    block();
    require(wait(client, [&] { client.showDetail(1); }) && client.detail()["notice"] == warning &&
            client.detail()["description"].toString().contains("Аннотация") && book("101")["detailed"].toBool() &&
            !book("203")["detailed"].toBool() && client.presentationWork().metadataVisits == 2,
            "the card shows received details and its own warning after a partial offline save");
    restore();
    require(wait(client, [&] { client.refreshDetail(); }) && client.detail()["notice"].toString().isEmpty() &&
            client.presentationWork().recordWrites == 1 && book("203")["detailed"].toBool(),
            "reloading the card repairs only the failed edition and clears its warning");
    client.resetPresentationWork();
    require(wait(client, [&] { client.refreshDetail(); }) && client.presentationWork().metadataVisits == 2 &&
            client.presentationWork().recordWrites == 0 && contents(records + "999.json") == unrelated,
            "identical verified details visit only the two editions and perform no writes");
    write(fault, "job_metadata401");
    client.refreshDetail();
    require(waitingForRefresh(fault), "detail request is waiting for session renewal");
    client.closeDetail();
    require(wait(client, [&] { write(fault, "release_with_error"); }) && !client.detailVisible() &&
            client.status().isEmpty() && !client.canRetry() && client.authenticated(),
            "a failed refresh cannot publish a file error for the closed card");
    write(fault, "detail_error");
    require(wait(client, [&] { client.showDetail(1); client.closeDetail(); }) && !client.detailVisible() &&
            client.status().isEmpty() && !client.canRetry(), "a late HTTP error cannot publish feedback for a closed card");
    write(fault, "");
    const auto queries = requests(root, "POST /api/v1/books/query");
    Client restarted(endpoint, data);
    restarted.startupRestoreSession();
    require(waitUntil([&] { return restarted.authenticated() && !restarted.libraryLoading(); }) &&
            restarted.offlineOnly() && requests(root, "POST /api/v1/books/query") == queries,
            "records without readable files still select Downloads and suppress the startup query");
    for (const auto &id : {QString("101"), QString("203")}) {
        const auto stored = ClientWorkerCheck::record(restarted, id).value("book").toObject();
        require(stored == book(id) && stored["selectedFile"].toObject()["id"].toInt() == id.toInt() &&
                stored["readingProgress"].toDouble() == (id == "101" ? 37.5 : 82.0),
                "detail omission preserves each edition's choice and percentage across restart");
    }
}

static void checkDownloadRecovery(const QUrl &endpoint, const QString &root, const QString &fault) {
    const QString body = "GET /api/v1/books/files/101/download";
    const auto tempBytes = [](const QString &scope) {
        qint64 bytes = 0;
        for (const auto &part : QDir(scope).entryInfoList({"101-*.part*"}, QDir::Files | QDir::Hidden))
            bytes += part.size();
        for (const auto &journal : QDir(scope + "/transfers").entryInfoList({"101-*.json*"}, QDir::Files | QDir::Hidden))
            bytes += journal.size();
        return bytes;
    };
    const auto prepare = [&](Client &client) {
        write(fault, "features");
        require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }) &&
                wait(client, [&] { client.showDetail(1); }), "prepare an isolated EPUB");
        client.selectFile(101);
        require(wait(client, [&] { client.downloadSelected(); }) && waitForMaintenance(client),
                "download a readable copy and settle its transfer");
    };
    {
        Client client(endpoint, root + "/recovery", nullptr, false);
        prepare(client);
        auto &registry = ClientWorkerCheck::registry(client);
        const auto scope = registry.scope(), recordPath = registry.recordPath("101");
        const auto file = registry.recordFile("101", registry.record("101"));
        const auto original = contents(file);
        auto corrupt = original;
        corrupt[corrupt.size() - 1] = char(corrupt.back() ^ 1);
        const auto invalid = [&] { return readObject(recordPath).value("invalid").toBool(); };
        WorkerGate gate(ClientWorkerCheck::executor(client), &client);
        require(waitUntil([&] { return gate.entered->load(); }), "F04 pause before reading the local file");
        require(!wait(client, [&] {
                    client.openFile(101, false);
                    require(QFile::rename(file, file + ".saved"), "F04 temporarily remove the file after selection");
                    gate.open();
                }) && !invalid() && client.status() == uiMessage("book_read_failed_retry").text() &&
                QFile::rename(file + ".saved", file),
                "F04 a transient read failure does not mark the book as damaged");
        write(file, corrupt);
        require(!wait(client, [&] { client.openFile(101, false); }) && invalid() &&
                !client.detail()["downloaded"].toBool(), "F04 refuse changed local bytes and persist the block");
        write(file, original);
        write(fault, "slow");
        const int before = requests(root, body);
        QTimer poll;
        bool swapped = false;
        QObject::connect(&poll, &QTimer::timeout, &client, [&] {
            if (readObject(root + "/requests.json").value(body).toInt() <= before) return;
            poll.stop();
            swapped = true;
            write(file, corrupt);
        });
        poll.start(5);
        require(!wait(client, [&] { client.verifyLibrary(); }) && swapped && invalid(),
                "F04 a replacement during the server comparison cannot unlock the file");
        write(file, original);
        write(fault, "features");
        require(wait(client, [&] { client.verifyLibrary(); }) && !invalid() &&
                client.detail()["downloaded"].toBool() && client.localFile(0) == file,
                "F04 a complete match restores the same file in the list and details");
        const int verified = requests(root, body);
        require(wait(client, [&] { client.openFile(101, false); }) && openedReaderPath == file &&
                requests(root, body) == verified, "F04 the restored book opens without another download");

        const auto intact = contents(recordPath);
        const auto foreign = scope + "/unrelated.part";
        write(foreign, "other file");
        write(fault, "audit_zip_file");
        for (int attempt = 0; attempt < 20; ++attempt) {
            require(!wait(client, [&] { client.downloadSelected(); }) &&
                    client.status() == uiMessage("the_saved_book_is_damaged_the_previous_book_is_still_available").text() &&
                    QDir(scope).entryList({"*.part"}, QDir::Files) == QStringList{"unrelated.part"} &&
                    QDir(scope + "/transfers").entryList({"*.json"}, QDir::Files).isEmpty(),
                    "F05 each rejected file removes its own staging file and journal before returning");
        }
        require(requests(root, body) == verified + 20 && tempBytes(scope) == 0 && contents(foreign) == "other file" &&
                contents(file) == original && contents(recordPath) == intact,
                "F05 twenty rejections leave zero staging bytes and preserve all existing files");
    }
    {
        Client reopened(endpoint, root + "/recovery");
        require(waitForLibrary(reopened) && waitForMaintenance(reopened), "F05 reload the library after rejection");
        const auto scope = ClientWorkerCheck::scope(reopened);
        const auto oldFile = reopened.localFile(0);
        require(!oldFile.isEmpty() && tempBytes(scope) == 0 && contents(scope + "/unrelated.part") == "other file",
                "F05 zero staging bytes after restart and no deletion of unrelated files");
        write(fault, "features");
        require(wait(reopened, [&] { reopened.login(reopened.server(), "demo", "demo"); }),
                "F05 reconnect for a valid replacement");
        reopened.showDownloaded(true);
        reopened.showDetail(1);
        write(fault, "audit_new_file");
        require(wait(reopened, [&] { reopened.downloadSelected(); }) && waitForMaintenance(reopened) &&
                reopened.localFile(0) != oldFile && !QFile::exists(oldFile) && tempBytes(scope) == 0 &&
                contents(scope + "/unrelated.part") == "other file",
                "F05 a valid retry replaces the old file without leaving staging bytes");
    }

    for (bool missing : {false, true}) {
        const auto data = root + (missing ? "/merged-missing" : "/merged-changed");
        const auto mode = missing ? "book_merged" : "book_merged_changed";
        QJsonObject blocked;
        QString oldFile, newFile;
        QByteArray original;
        {
            Client client(endpoint, data, nullptr, false);
            prepare(client);
            auto &registry = ClientWorkerCheck::registry(client);
            const auto path = registry.recordPath("101");
            auto record = registry.record("101");
            oldFile = registry.recordFile("101", record);
            original = contents(oldFile);
            const QJsonObject point{{"cfi", "epubcfi(/6/2!/4/42/1)"}, {"percentage", 42}};
            record["progress"] = QJsonObject{{"profile", fakeProfile}, {"outgoing", point},
                {"conflictRemote", point}, {"conflictLocal", "epubcfi(/6/2!/4/62/1)"}, {"futureField", 17}};
            record["unknown"] = true;
            require(registry.saveRecord("101", record) && (!missing || QFile::remove(oldFile)),
                    "F03 keep an unsent position and a conflict in the previous edition");
            const auto local = fakePosition, applied = appliedCfi;
            const QString incoming = "GET /api/v1/reading-progress?fileId=101", outgoing = "PUT /api/v1/reading-progress";
            const auto reads = requests(root, incoming), writes = requests(root, outgoing);
            write(fault, mode);
            require(!wait(client, [&] { client.refreshDetail(); }) && client.detail()["mergedEdition"].toBool(),
                    "F03 offer an explicit clean edition for changed or missing local bytes");
            blocked = readObject(path);
            require(blocked.value("progress") == record.value("progress") && blocked.value("bookId") == 1 &&
                    blocked.value("mergedInto") == 77, "F03 the offer leaves ownership and the journal intact");
            write(fault, "book_merged_missing");
            require(!wait(client, [&] { client.downloadMergedEdition(); }) && readObject(path) == blocked,
                    "F03 the target must still contain the requested file");
            write(fault, "features");
            require(!wait(client, [&] { client.downloadMergedEdition(); }) && readObject(path) == blocked,
                    "F03 an expired merge is not permission to change ownership");
            write(fault, mode);
            require(QFile::rename(path, path + ".saved") && QDir().mkdir(path),
                    "F03 prevent registry replacement after file promotion");
            const auto journals = registry.scope() + "/transfers";
            require(!wait(client, [&] { client.downloadMergedEdition(); }) &&
                    !QDir(journals).entryList({"*.json"}, QDir::Files).isEmpty() &&
                    QDir().rmdir(path) && QFile::rename(path + ".saved", path) &&
                    readObject(path) == blocked && registry.record("101") == blocked &&
                    (missing || contents(oldFile) == original),
                    "F03/F05 failed publication keeps old ownership and the recovery journal");
            require(wait(client, [&] { client.downloadMergedEdition(); }) && waitForMaintenance(client),
                    "F03 retry the explicit edition after restoring storage");
            const auto fresh = readObject(path);
            newFile = registry.recordFile("101", fresh);
            require(fresh.value("bookId") == 77 && !fresh.contains("progress") && !fresh.contains("mergedInto") &&
                    fresh.value("archivedEditions").toArray() == QJsonArray{blocked} &&
                    newFile != oldFile && !contents(newFile).isEmpty() &&
                    (missing || (contents(oldFile) == original && contents(newFile) != original)) &&
                    requests(root, incoming) == reads && requests(root, outgoing) == writes &&
                    fakePosition == local && appliedCfi == applied,
                    "F03 publish a distinct clean copy without transferring the old position");
        }
        Client reopened(endpoint, data);
        require(waitForLibrary(reopened) && waitForMaintenance(reopened), "F03 reload the merged library");
        reopened.showDownloaded(true);
        reopened.showDetail(77);
        require(reopened.detail()["archivedEditions"].toList().size() == (missing ? 0 : 1) &&
                wait(reopened, [&] { reopened.openFile(101, false); }) && openedReaderPath == newFile &&
                wait(reopened, [&] { reopened.openArchivedEdition(0); }) == !missing &&
                openedReaderPath == (missing ? newFile : oldFile) &&
                ClientWorkerCheck::record(reopened, "101").value("archivedEditions").toArray() == QJsonArray{blocked},
                "F03 restart preserves the old journal and opens both available files offline");
    }
    write(fault, "");
}

static QByteArray checkPdfReplacement(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto data = root + "/pdf-replacement";
    const auto savedOpened = opened;
    const auto savedPath = openedReaderPath;
    const auto savedScan = scanned;
    QString originalPath, replacementPath;
    QByteArray original;
    {
        Client client(endpoint, data, nullptr, false);
        write(fault, "features");
        require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }) &&
                wait(client, [&] { client.showDetail(1); }), "F01 prepare an isolated PDF download");
        client.selectFile(201);
        require(wait(client, [&] { client.downloadSelected(); }) && waitForMaintenance(client),
                "F01 download the original document");
        originalPath = client.localFile(0);
        original = contents(originalPath);
        require(original.contains("PDF test") && validContent(originalPath, "pdf") && !client.detail()["hasPdfBackup"].toBool(),
                "F01 the original PDF has content and a cross-reference table");
        write(fault, "pdf_padding");
        require(!wait(client, [&] { client.verifyLibrary(); }) && client.detail()["remoteFileChanged"].toBool(),
                "F01 a same-size server mismatch offers an explicit replacement");
        const auto recordPath = ClientWorkerCheck::registry(client).recordPath("201");
        const auto record = contents(recordPath);
        for (const auto *mode : {"pdf_padding", "pdf_bad_xref", "pdf_truncated"}) {
            write(fault, mode);
            require(!wait(client, [&] { client.downloadSelected(); }), "F01 reject a damaged PDF replacement");
            ClientWorkerCheck::cleanup(client);
            require(waitForMaintenance(client) && contents(recordPath) == record &&
                    client.localFile(0) == originalPath && contents(originalPath) == original,
                    "F01 cleanup preserves the original PDF and record after rejection");
        }
        write(fault, "pdf_revised");
        auto &executor = ClientWorkerCheck::executor(client);
        WorkerGate beforeHash(executor, &client);
        require(waitUntil([&] { return beforeHash.entered->load(); }), "F01 hold the PDF worker before hashing");
        client.downloadSelected();
        require(waitUntil([&] { return bool(ClientWorkerCheck::task(client)); }), "F01 the previous PDF hash is queued");
        const auto hash = ClientWorkerCheck::task(client);
        WorkerGate validation(executor, &client);
        beforeHash.open();
        require(waitUntil([&] {
            const auto task = ClientWorkerCheck::task(client);
            return validation.entered->load() && task && task != hash && client.downloadCancellable();
        }), "F01 hold the revised PDF at the validation step");
        const auto pending = ClientWorkerCheck::task(client);
        require(!wait(client, [&] { client.cancelDownload(); }) && pending->load() && !client.downloading(),
                "F01 cancel validation before the revised PDF is published");
        validation.open();
        require(waitForMaintenance(client) && contents(recordPath) == record &&
                client.localFile(0) == originalPath && contents(originalPath) == original,
                "F01 delayed validation cannot replace the original after cancellation");
#ifdef BOOKORBIT_PDF_STORAGE_CHECK
        pdfStorageScope = ClientWorkerCheck::scope(client);
        pdfStorageBytes = original.size();
        failPdfSync = true;
        const bool accepted = wait(client, [&] { client.downloadSelected(); });
        const bool injected = !failPdfSync.exchange(false);
        require(injected && !accepted && waitForMaintenance(client) && contents(recordPath) == record &&
                client.localFile(0) == originalPath && contents(originalPath) == original,
                "F01 ENOSPC during PDF staging leaves the original record and file intact");
#endif
    }
    {
        Client client(endpoint, data);
        require(waitForLibrary(client) && waitForMaintenance(client) && client.localFile(0) == originalPath &&
                wait(client, [&] { client.openFile(201, false); }) && openedReaderPath == originalPath,
                "F01 the original is still selected and opens offline after restart");
        write(fault, "features");
        require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }),
                "F01 sign in again to retry the replacement");
        client.showSyncFile(201);
        write(fault, "pdf_revised");
        require(wait(client, [&] { client.downloadSelected(); }) && waitForMaintenance(client),
                "F01 a structurally valid revised PDF is accepted");
        auto &registry = ClientWorkerCheck::registry(client);
        const auto record = registry.record("201");
        replacementPath = registry.recordFile("201", record);
        require(replacementPath != originalPath && contents(replacementPath).contains("PDF edit") &&
                registry.recordFile("201", record["previousPdf"].toObject()) == originalPath &&
                contents(originalPath) == original &&
                QDir(registry.scope() + "/transfers").entryList({"*.json"}).isEmpty(),
                "F01 publish the revised PDF with a recovery path independent of transfer journals");
    }
    {
        Client client(endpoint, data);
        require(waitForLibrary(client) && waitForMaintenance(client), "F01 reload the active and recovery PDF");
        ClientWorkerCheck::cleanup(client);
        auto &registry = ClientWorkerCheck::registry(client);
        require(waitForMaintenance(client) && client.localFile(0) == replacementPath &&
                registry.recordFile("201", registry.record("201")["previousPdf"].toObject()) == originalPath &&
                contents(originalPath) == original &&
                wait(client, [&] { client.openFile(201, false); }) && openedReaderPath == replacementPath,
                "F01 restart and orphan cleanup keep the original while opening the revised PDF");
        client.showSyncFile(201);
        const auto record = contents(registry.recordPath("201"));
        const auto connects = networkConnectCalls;
        const auto modified = QByteArray(original).replace("PDF test", "PDF mine");
        require(client.detail()["hasPdfBackup"].toBool() && wait(client, [&] { client.openPdfBackup(); }) &&
                openedReaderPath == originalPath && networkConnectCalls == connects &&
                client.localFile(0) == replacementPath && contents(registry.recordPath("201")) == record,
                "F01 the offline card opens the protected copy without replacing the active PDF");
        write(originalPath, modified);
        openedReaderPath.clear();
        require(!wait(client, [&] { client.openPdfBackup(); }) && openedReaderPath.isEmpty() &&
                client.status() == uiMessage("pdf_backup_unavailable").text() &&
                client.localFile(0) == replacementPath && contents(registry.recordPath("201")) == record,
                "F01 a same-size modification of the backup cannot open or invalidate the current file");
        write(originalPath, original);
        client.closeDetail();
        write(fault, "features");
        require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }),
                "F01 sign in to check PDF recovery rotation");
        client.showSyncFile(201);
        const auto active = [&] { return registry.recordFile("201", registry.record("201")); };
        const auto backup = [&] { return registry.recordFile("201", registry.record("201")["previousPdf"].toObject()); };
        const auto download = [&](const char *mode, bool replaceBackup = false) {
            write(fault, mode);
            return wait(client, [&] { client.downloadSelected(replaceBackup); });
        };
        require(download("pdf_revised") && active() == replacementPath && backup() == originalPath,
                "F01 an identical download does not rotate the backup");
        require(!download("pdf_padding", true) && waitForMaintenance(client) && active() == replacementPath &&
                backup() == originalPath && contents(originalPath) == original,
                "F01 a rejected third version leaves both PDFs in place");
        require(download("pdf_updated") && waitForMaintenance(client) && contents(active()).contains("PDF next") &&
                backup() == originalPath && contents(originalPath) == original && !QFile::exists(replacementPath) &&
                wait(client, [&] { client.openPdfBackup(); }) && openedReaderPath == originalPath,
                "F01 neither opening the current PDF nor a failed replacement authorizes replacing the backup");
        require(download("pdf_revised") && waitForMaintenance(client) && backup() == originalPath,
                "F01 the backup survives repeated unconfirmed downloads");
        replacementPath = active();
        const auto savedBlocked = blockedPath;
        blockedPath = originalPath;
        require(download("pdf_updated", true) && waitForMaintenance(client) && contents(active()).contains("PDF next") &&
                backup() == replacementPath && contents(replacementPath).contains("PDF edit") &&
                contents(originalPath) == original,
                "F01 explicit confirmation rotates the backup but retains an older PDF while it is open");
        blockedPath = savedBlocked;
        write(originalPath, modified);
        ClientWorkerCheck::cleanup(client);
        require(waitForMaintenance(client) && contents(originalPath) == modified,
                "F01 the oldest file is protected if its bytes changed outside BookOrbit");
        write(originalPath, original);
        ClientWorkerCheck::cleanup(client);
        require(waitForMaintenance(client) && !QFile::exists(originalPath) && backup() == replacementPath &&
                QDir(registry.scope() + "/transfers").entryList({"*.json"}).isEmpty(),
                "F01 cleanup retires only the oldest closed version");
        require(QFile::remove(active()) && download("pdf_updated") && waitForMaintenance(client) &&
                backup() == replacementPath && contents(replacementPath).contains("PDF edit"),
                "F01 repair of a missing active PDF preserves the last good copy");
        const auto repaired = active();
        require(QFile::remove(backup()) && download("pdf_revised") && waitForMaintenance(client) &&
                backup() == repaired && contents(repaired).contains("PDF next") && !QFile::exists(replacementPath),
                "F01 a manually removed backup is replaced on the next change");
        const auto intact = active();
        write(repaired, modified);
        require(download("pdf_updated") && waitForMaintenance(client) && backup() == intact &&
                contents(repaired) == modified && wait(client, [&] { client.openPdfBackup(); }) &&
                openedReaderPath == intact, "F01 a modified backup cannot displace the last intact PDF or be deleted");
    }
    opened = savedOpened;
    openedReaderPath = savedPath;
    scanned = savedScan;
    write(fault, "");
    return original;
}

int main(int argc, char **argv) {
#ifdef BOOKORBIT_DESKTOP_CHECK
    QGuiApplication app(argc, argv);
#else
    qputenv("QT_PLUGIN_PATH", "/ebrmain/plugins");
    QCoreApplication app(argc, argv);
#endif
    ProgressCacheScope progressCaches;
    QTranslator russian;
    require(russian.load(":/translations/bookorbit_ru.qm"), "Russian translation catalog loaded");
    app.installTranslator(&russian);
    QLocale::setDefault(QLocale("ru"));
    if (argc==4 && QString::fromLocal8Bit(argv[1])=="--resolve-cfi") {
        QString point; double percentage=0;
        require(epubPosition(QString::fromLocal8Bit(argv[2]),QString::fromLocal8Bit(argv[3]),&percentage,&point),
                "resolve supplied EPUB and CFI without mutation");
        std::printf("point=%s approximatePercentage=%.8f\n",qPrintable(point),percentage);
        return 0;
    }
    const QUrl endpoint(qEnvironmentVariable("BOOKORBIT_TEST_ENDPOINT", "http://host.containers.internal:8766"));
#ifdef BOOKORBIT_DESKTOP_CHECK
    if (argc == 4 && QByteArray(argv[3]) == "--stream-limit") {
        checkStreamedBookLimit(endpoint, QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
        return 0;
    }
#endif
    require(argc == 3, "data directory and fixture fault file supplied");
    const QString root = QString::fromLocal8Bit(argv[1]), fault = QString::fromLocal8Bit(argv[2]);
    if (qEnvironmentVariableIsSet("BOOKORBIT_CHECK_RECOVERY")) {
        checkDownloadRecovery(endpoint, root, fault);
        return 0;
    }
    if (qEnvironmentVariableIsSet("BOOKORBIT_CHECK_PDF")) {
        checkPdfReplacement(endpoint, root, fault);
        return 0;
    }
    Client c(endpoint, root); require(waitForLibrary(c),"registry snapshot loaded");
    write(fault, "");
    require(!c.configure("http://example.com", "demo"), "reject non-local HTTP");
    require(!c.configure("https://user:secret@example.com", "a"), "reject URL credentials");
    require(!c.configure("https://example.com?token=secret", "a"), "reject URL query");
    {
        const QString tlsRoot=root+"/tls-host-switch";
        require(QDir().mkpath(tlsRoot+"/certificates") &&
            QFile::copy(":/books-lan-ca.pem",tlsRoot+"/certificates/first.example.test.pem"),
            "seed a CA trusted only by the first host");
        const auto ca=QSslCertificate::fromPath(tlsRoot+"/certificates/first.example.test.pem");
        Client tls(endpoint,tlsRoot);
        require(!ca.isEmpty() && waitForLibrary(tls) && tls.configure("https://first.example.test","demo") && waitForLibrary(tls),
            "configure first TLS host");
        const auto firstRequest=ClientWorkerCheck::sessionRequest(tls,"/api/v1/books/query");
        require(firstRequest.sslConfiguration().caCertificates().contains(ca.first()) &&
            tls.configure("https://second.example.test","demo") && waitForLibrary(tls),"first host loads its scoped CA");
        const auto secondRequest=ClientWorkerCheck::sessionRequest(tls,"/api/v1/books/query");
        require(secondRequest.url().host()=="second.example.test" &&
            !secondRequest.sslConfiguration().caCertificates().contains(ca.first()),
            "switching TLS hosts removes the previous host's private CA from built requests");
    }
    {
        Client rejected(endpoint,root+"/rejected-login");
        require(waitForLibrary(rejected),"load isolated rejected login account");
        const int logins=QFile::exists(root+"/requests.json") ? requests(root,"POST /api/v1/auth/login") : 0;
        require(!wait(rejected,[&] { rejected.login(rejected.server(),"demo","wrong-password"); }) &&
            !rejected.authenticated() && !rejected.hasSavedSession() &&
            requests(root,"POST /api/v1/auth/login")==logins+1 &&
            !QFile::exists(ClientWorkerCheck::scope(rejected)+"/session.json"),
            "HTTP 401 login does not authenticate, save credentials or replay the login");
    }
    int configured = 0;
    const auto settingsConnection = QObject::connect(&c, &Client::completed, &c, [&](const QString &operation, bool) {
        if (operation == "settings") ++configured;
    });
    require(wait(c, [&] { c.login(c.server(), "demo", "demo"); }) && configured == 1, "login configures account exactly once");
    QObject::disconnect(settingsConnection);
    const QString sessionFile = root+"/"+QString::fromLatin1(QCryptographicHash::hash((endpoint.toString()+"\ndemo").toUtf8(), QCryptographicHash::Sha256).toHex().left(24))+"/session.json";
    require(c.hasSavedSession() && contents(sessionFile).contains("refreshToken") && !contents(sessionFile).contains("password"),
            "successful login saves refresh token without password");
    Client resumed(endpoint, root); require(waitForLibrary(resumed),"registry snapshot loaded");
    int restoredSettings = 0;
    QObject::connect(&resumed, &Client::completed, &resumed, [&](const QString &operation, bool) {
        if (operation == "settings") ++restoredSettings;
    });
    require(resumed.hasSavedSession() && wait(resumed, [&] { resumed.login(resumed.server()+"/", "demo", ""); }) &&
            resumed.authenticated() && restoredSettings == 0,
            "restart restores the session without entering a password");
    Client pending(endpoint,root); require(waitForLibrary(pending),"registry snapshot loaded");
    const int refreshBefore = requests(root,"POST /api/v1/auth/refresh");
    require(!wait(pending,[&] { pending.login("https://other.example.test","demo",""); }) &&
            !wait(pending,[&] { pending.login(pending.server(),"other-user",""); }) &&
            pending.hasSavedSession() && !pending.authenticated() && pending.server()==endpoint.toString() &&
            requests(root,"POST /api/v1/auth/refresh")==refreshBefore, "blank password cannot restore another server or user");
    write(fault,"error");
    require(!wait(pending,[&] { pending.restoreSession(); }) && pending.hasSavedSession() && QFile::exists(sessionFile),
            "refresh 503 retains saved session for a later retry");
    write(fault,"");
    require(wait(pending,[&] { pending.restoreSession(); }) && pending.authenticated(), "saved session can be restored after transient refresh failure");
    require(waitUntil([&] { return ClientWorkerCheck::coversIdle(c) && ClientWorkerCheck::coversIdle(resumed) &&
            ClientWorkerCheck::coversIdle(pending); }), "finish previous cover requests before measuring startup traffic");
    {
        const int prompts = networkConnectCalls;
        const int refreshes = requests(root,"POST /api/v1/auth/refresh");
        Client restarted(endpoint,root);
        networkAvailable = false;
        restarted.startupRestoreSession();
        require(waitForLibrary(restarted) && restarted.hasSavedSession() && !restarted.authenticated() &&
                !ClientWorkerCheck::sessionRestoreReply(restarted) && networkConnectCalls == prompts &&
                requests(root,"POST /api/v1/auth/refresh") == refreshes,
                "offline startup preserves the session without requesting a connection");
        networkAvailable = true;
    }
    {
        const auto oldSession = contents(sessionFile);
        const int prompts = networkConnectCalls;
        const int refreshes = requests(root,"POST /api/v1/auth/refresh");
        const int catalogRequests = requests(root,"POST /api/v1/books/query");
        FileExecutor executor;
        WorkerGate gate(executor, &app);
        Client restarted(executor, endpoint, root);
        int completed = 0;
        QObject::connect(&restarted,&Client::completed,&restarted,[&] { ++completed; });
        restarted.startupRestoreSession();
        require(waitUntil([&] { return restarted.authenticated() && gate.entered->load(); }) &&
                restarted.libraryLoading() && requests(root,"POST /api/v1/books/query") == catalogRequests,
                "a restored session waits for the registry snapshot before background browsing");
        gate.open();
        require(waitUntil([&] { return restarted.authenticated() && restarted.books().size() == 3; }) &&
                !restarted.busy() && !completed && restarted.status().isEmpty() && networkConnectCalls == prompts &&
                requests(root,"POST /api/v1/auth/refresh") == refreshes+1 &&
                requests(root,"POST /api/v1/books/query") == catalogRequests+1 &&
                restarted.hasSavedSession() && contents(sessionFile) != oldSession,
                "online startup persists the rotated session and loads an empty local library's catalog quietly");
    }
    {
        const int prompts = networkConnectCalls;
        const int before = requests(root, "POST /api/v1/books/query");
        FileExecutor executor;
        WorkerGate gate(executor, &app);
        Client restarted(executor, endpoint, root);
        restarted.startupRestoreSession();
        require(waitUntil([&] { return restarted.authenticated() && gate.entered->load(); }) && restarted.libraryLoading(),
                "choose a tab while the initial library snapshot is pending");
        restarted.selectTab(0);
        gate.open();
        require(waitForRecents(restarted) && restarted.offlineOnly() && !restarted.busy() &&
                requests(root, "POST /api/v1/books/query") == before && networkConnectCalls == prompts,
                "a user choice of Downloads beats background browsing even when the registry is empty");
    }
    for (const QByteArray faultMode : {"audit_catalog_error", "bad_catalog_json"}) {
        Client restarted(endpoint,root);
        write(fault,faultMode);
        int completed = 0;
        QObject::connect(&restarted,&Client::completed,&restarted,[&] { ++completed; });
        restarted.startupRestoreSession();
        require(waitUntil([&] { return restarted.canRetry(); }) && restarted.authenticated() &&
                restarted.books().isEmpty() && !restarted.busy() && !completed &&
                restarted.feedback()["context"] == "catalog" && restarted.feedback()["result"] == "error" &&
                !restarted.status().isEmpty(),
                "startup catalog failure reports catalog feedback and offers retry");
        write(fault,"");
        require(wait(restarted,[&] { restarted.retry(); }) && restarted.books().size() == 3 && !restarted.canRetry(),
                "retry loads catalog after a startup catalog error");
    }
    {
        const int refreshes = requests(root,"POST /api/v1/auth/refresh");
        const int catalogRequests = requests(root,"POST /api/v1/books/query");
        const int collectionRequests = requests(root,"GET /api/v1/collections");
        Client restarted(endpoint,root);
        write(fault,"hold_refresh");
        restarted.startupRestoreSession();
        require(waitForLibrary(restarted) && waitingForRefresh(fault) && !restarted.busy(),
                "background refresh stays pending without making the client busy");
        require(wait(restarted,[&] {
            restarted.selectTab(2);
            write(fault,"");
        }) && restarted.authenticated() && restarted.collectionsView() && !restarted.collections().isEmpty() &&
                requests(root,"POST /api/v1/auth/refresh") == refreshes+1 &&
                requests(root,"POST /api/v1/books/query") == catalogRequests &&
                requests(root,"GET /api/v1/collections") == collectionRequests+1,
                "explicit collections navigation shares the in-flight refresh");
    }
    {
        const QString accountRoot = root+"/startup-account-switch";
        const QString accountsFile = accountRoot+"/accounts.json";
        const QString firstScope = accountRoot+"/"+QFileInfo(sessionFile).dir().dirName();
        const auto saved = contents(sessionFile);
        require(QDir().mkpath(firstScope), "create isolated account switch fixture");
        write(accountsFile, contents(root+"/accounts.json"));
        write(firstScope+"/session.json", saved);
        Client restarted(endpoint,accountRoot);
        write(fault,"hold_refresh");
        restarted.startupRestoreSession();
        require(waitForLibrary(restarted) && waitingForRefresh(fault), "start refresh under the original account");
        const auto oldReply = ClientWorkerCheck::sessionRestoreReply(restarted);
        require(oldReply && restarted.configure(restarted.server(),"other-user") && waitForLibrary(restarted),
                "change account while refresh is pending");
        write(fault,"");
        require(waitUntil([&] { return oldReply.isNull(); }) && restarted.username() == "other-user" &&
                !restarted.authenticated() && !restarted.hasSavedSession() &&
                !QFile::exists(ClientWorkerCheck::scope(restarted)+"/session.json") && contents(firstScope+"/session.json") == saved,
                "old refresh reply leaves both account scopes' credentials intact");
    }
    {
        require(waitUntil([&] { return ClientWorkerCheck::coversIdle(c) && ClientWorkerCheck::coversIdle(resumed) &&
            ClientWorkerCheck::coversIdle(pending); }),"settle other accounts before holding a specific cover");
        Client oldCover(endpoint,root+"/cover-account-switch");
        require(waitForLibrary(oldCover),"load isolated cover account");
        write(fault,"hold_cover");
        require(wait(oldCover,[&] { oldCover.login(oldCover.server(),"demo","demo"); }) &&
            waitUntil([&] {
                QFile state(fault);
                return state.open(QIODevice::ReadOnly) && state.readAll()=="cover_waiting";
            }),"hold an old account's cover HTTP response");
        const auto oldReply=ClientWorkerCheck::coverReply(oldCover);
        const QString oldScope=ClientWorkerCheck::scope(oldCover);
        const auto coverIndex=[](const QString &scope) {
            QFile file(scope+"/cover-index.json");
            return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
        };
        const auto oldIndex=coverIndex(oldScope);
        require(oldReply && oldReply->url().path()=="/api/v1/books/1/thumbnail" && !oldIndex.contains("1") &&
            !QFile::exists(oldScope+"/cover-1.png"),"the held response belongs to uncached cover 1");
        require(oldReply && oldCover.configure("https://other.example.test","other-user") && waitForLibrary(oldCover),
            "switch host and account while a cover response is pending");
        const auto newIndex=coverIndex(ClientWorkerCheck::scope(oldCover));
        write(fault,"");
        require(waitUntil([&] { return oldReply.isNull() && ClientWorkerCheck::coversIdle(oldCover); }) &&
            oldCover.coverUrl(1).isEmpty() && !oldCover.authenticated() &&
            !QFile::exists(oldScope+"/cover-1.png") &&
            coverIndex(oldScope)==oldIndex && !coverIndex(oldScope).contains("1") &&
            coverIndex(ClientWorkerCheck::scope(oldCover))==newIndex &&
            !newIndex.contains("1"),
            "old host's late cover cannot publish pixels or cache metadata into either account");
    }
    write(sessionFile, QJsonDocument(QJsonObject{{"refreshToken", QString(64, '0')}, {"password", "legacy secret"}}).toJson());
    require(QFile::setPermissions(sessionFile, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther), "seed permissive legacy session");
    Client migrated(endpoint, root); require(waitForLibrary(migrated),"registry snapshot loaded");
    require(migrated.hasSavedSession() && !contents(sessionFile).contains("password") &&
            !(QFileInfo(sessionFile).permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther)),
            "legacy password file is rewritten as private token-only session");
    const QString unprotectedRoot=root+"/session-storage-failure";
    const QString accountKey=QString::fromLatin1(QCryptographicHash::hash((endpoint.toString()+"\ndemo").toUtf8(),QCryptographicHash::Sha256).toHex().left(24));
    require(QDir().mkpath(unprotectedRoot+"/"+accountKey+"/session.json"), "inject session storage failure");
    Client unprotected(endpoint,unprotectedRoot,nullptr,false); require(waitForLibrary(unprotected),"registry snapshot loaded");
    require(wait(unprotected,[&] { unprotected.login(unprotected.server(), "demo","demo"); }) && unprotected.authenticated() &&
            !unprotected.hasSavedSession() && !unprotected.sessionWarning().isEmpty(),
            "unsafe session storage does not undo successful login");
    write(fault, "always401");
    require(!wait(unprotected, [&] { unprotected.refresh(); }) && !unprotected.authenticated() &&
            !unprotected.hasSavedSession() && !unprotected.sessionWarning().isEmpty(),
            "failed session deletion still invalidates in-memory state and leaves a warning");
    write(fault, "");
    require(wait(c, [&] { c.showDownloaded(false); }), "opening catalog fetches online");
    require(c.books().size() == 3, "catalog contains three books");
    const QString catalogPath = QFileInfo(sessionFile).absolutePath()+"/catalog.json";
    require(!QFile::exists(catalogPath), "online catalog is never saved to disk");
    write(catalogPath, "{\"items\":[{\"id\":999,\"title\":\"stale\"}],\"page\":0,\"total\":1}");
    Client noCache(endpoint, root); require(waitForLibrary(noCache),"registry snapshot loaded");
    require(noCache.books().isEmpty() && noCache.status().isEmpty() && !QFile::exists(catalogPath),
            "restart discards obsolete catalog and duplicate sign-in prompt");
    const auto cachedCatalog = c.books();
    c.showDownloaded(true);
    write(fault, "error");
    const int beforeReturn = requests(root, "POST /api/v1/books/query");
    c.selectTab(1);
    require(!c.busy() && c.books() == cachedCatalog && requests(root, "POST /api/v1/books/query") == beforeReturn,
            "returning to the catalog shows remembered books without a request");
    require(!wait(c, [&] { c.selectTab(1); }) && c.books() == cachedCatalog,
            "a failed explicit refresh preserves the catalog page");
    write(fault, "");
    require(wait(c, [&] { c.retry(); }) && c.books().size() == 3, "catalog retry restores fresh online books");
    write(fault, "renew");
    const int beforeCatalogReplay=requests(root,"POST /api/v1/books/query");
    const int beforeCatalogRefresh=requests(root,"POST /api/v1/auth/refresh");
    require(wait(c, [&] { c.refresh(); }) && c.authenticated() &&
        requests(root,"POST /api/v1/books/query")==beforeCatalogReplay+2 &&
        requests(root,"POST /api/v1/auth/refresh")==beforeCatalogRefresh+1,
        "safe POST catalog renews once and performs exactly one replay");
    require(!c.books()[1].toMap()["needsRepair"].toBool(), "new book offers first download, not repair");
    write(fault, "renew");
    require(wait(c, [&] { c.download(0); }) && c.authenticated(), "download 401 renews session and retries once");
    const auto file = c.localFile(0), original = QString::fromLatin1(QCryptographicHash::hash(contents(file), QCryptographicHash::Sha256).toHex());
    require(scanned == file, "completed download notifies native scanner");
    indexed = false; scanned.clear();
    require(!wait(c, [&] { c.open(0); }) && !opened && scanned == file, "unindexed book cannot open before native registration");
    indexed = true;
    require(wait(c, [&] { c.open(0); }) && opened, "indexed book can open");
    {
        require(waitUntil([&] { return ClientWorkerCheck::coversIdle(c); }), "finish previous cover requests before measuring reader startup traffic");
        const auto saved = contents(sessionFile);
        const int catalogRequests = requests(root,"POST /api/v1/books/query");
        const int prompts = networkConnectCalls;
        Client restarted(endpoint,root);
        write(fault,"hold_refresh");
        restarted.startupRestoreSession();
        require(waitForLibrary(restarted) && waitingForRefresh(fault) && restarted.offlineOnly(), "downloaded library starts while refresh is pending");
        opened = false;
        require(wait(restarted,[&] { restarted.openFile(101,false); }) && opened &&
                !restarted.authenticated() && ClientWorkerCheck::sessionRestoreReply(restarted),
                "local reader opens before the server returns a refreshed session");
        const auto feedback = restarted.feedback();
        write(fault,"");
        require(waitUntil([&] { return restarted.authenticated(); }) && restarted.offlineOnly() &&
                restarted.feedback() == feedback && restarted.hasSavedSession() && contents(sessionFile) != saved &&
                requests(root,"POST /api/v1/books/query") == catalogRequests && networkConnectCalls == prompts,
                "successful refresh rotates credentials after opening and leaves that file operation intact");
    }
    {
        const auto saved = contents(sessionFile);
        for (const QByteArray faultMode : {"error", "expired"}) {
            const bool expired = faultMode == "expired";
            Client restarted(endpoint,root);
            require(waitForLibrary(restarted) && restarted.hasSavedSession(), "load local book and session for refresh error");
            auto release = std::make_shared<QSemaphore>();
            ClientWorkerCheck::executor(restarted).submit(&restarted,[release](const FileCancellation &) {
                release->acquire();
                return true;
            },[](bool,bool) {});
            write(fault, faultMode);
            opened = false;
            int completions = 0;
            QObject::connect(&restarted,&Client::completed,&restarted,[&] { ++completions; });
            restarted.startupRestoreSession();
            restarted.openFile(101,false);
            const auto fileFeedback = restarted.feedback();
            const auto fileTask = ClientWorkerCheck::task(restarted);
            require(fileTask && restarted.busy(), "local file worker is pending during refresh");
            require(waitUntil([&] { return !ClientWorkerCheck::sessionRestoreReply(restarted); }) &&
                    !restarted.authenticated() && restarted.hasSavedSession() != expired &&
                    QFile::exists(sessionFile) != expired && restarted.feedback() == fileFeedback &&
                    restarted.offlineOnly() && restarted.busy() && !completions && !fileTask->load(),
                    expired ? "background 401 clears only credentials while the local file worker continues" :
                              "background 503 preserves credentials and leaves the local file worker intact");
            require(wait(restarted,[&] { release->release(); }) && opened && completions == 1,
                    "local file opens successfully after a background refresh error");
        }
        write(fault,"");
        write(sessionFile,saved);
        require(QFile::setPermissions(sessionFile, QFileDevice::ReadOwner|QFileDevice::WriteOwner),
                "restore protected session fixture for remaining checks");
    }
    require(wait(c, [&] { c.download(1); }), "download second book");
    const auto scope = QFileInfo(file).absolutePath();
    require(QFile::exists(scope+"/records/101.json") && !QFile::exists(scope+"/downloads.json"), "per-book records replace shared registry");
    double percent=0;
    require(c.syncSummary()["total"].toInt()==2 && c.syncSummary()["synced"].toInt()==0, "downloaded EPUBs start unverified in the independent sync list");
    QVariantMap preview;
    require(epubPosition(file,"epubcfi(/6/2!/4/14/1:0)",nullptr,nullptr,&preview) &&
            preview["chapter"].toString()=="Тестовая книга 1" && preview["excerpt"].toString().startsWith("Книга 1, абзац 006"),
            "position preview resolves the exact paragraph and preceding heading");
    require(!epubPosition(file,"epubcfi(/6/2!/4/9999/1)",nullptr,nullptr,&preview) && preview.isEmpty(),
            "invalid coordinate clears preview instead of retaining stale text");
    require(epubPosition(file,"epubcfi(/6/2!/4/14/1:65)",&percent) && percent>0 && percent<100, "resolve CFI and estimate text percentage");
    require(!epubPosition(file,"epubcfi(/6/2!/4/9999/1)",nullptr) &&
            !epubPosition(file,"epubcfi(/6/2!/4/14/1:99999)",nullptr), "reject out-of-book positions");
    QString point;
    require(epubPosition(file,"epubcfi(/6/2!/4,/14/1:0,/16/1:1)",&percent,&point) &&
            point=="epubcfi(/6/2!/4/14/1:0)", "validate both range endpoints and select its start");
    require(epubPosition(file,"epubcfi(/6/2!/4/14/1,:0,:20)",nullptr,&point) &&
            point=="epubcfi(/6/2!/4/14/1:0)", "resolve offsets relative to shared text node");
    for (const auto *cfi : {"epubcfi(/6/2!/4,/14/1:0,/16/1:99999)",
                            "epubcfi(/6/2!/4,/16/1:1,/14/1:0)",
                            "epubcfi(/6/2!/4/14/1,:20,:10)",
                            "epubcfi(/6/2!/4,/14/1:0,/9999/1)",
                            "epubcfi(/6/2!/4,2,/8/1)",
                            "epubcfi(/6/2!/4,/14/1:0,)",
                            "epubcfi(/6/2!/4,/14/1:0,/16/1:1,/18)"})
        require(!epubPosition(file,QString::fromLatin1(cfi),nullptr), "reject invalid or reversed range without applying its start");
    require(epubPosition(root+"/compressed.epub","epubcfi(/6/2!/4/14/1:65)",&percent), "resolve deflated ZIP member with CRC verification");
    require(epubPosition(root+"/multi.epub","epubcfi(/6/4[second]!/4/14[p6]/1:65)",&percent) && percent>50,
            "resolve second spine and validate element ID assertions");
    require(!epubPosition(root+"/multi.epub","epubcfi(/6/4[wrong]!/4/14/1)",nullptr), "reject wrong CFI ID assertion");
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/14/1:65)";
    require(wait(c,[&] { c.showDetail(1); }), "open details before syncing reading progress");
    auto *progressModel=c.bookModel();
    int progressChanges=0,progressResets=0;
    const auto progressRoles=progressModel->roleNames();
    const int progressRole=progressRoles.key("readingProgress");
    const auto progressConnection=QObject::connect(progressModel,&QAbstractItemModel::dataChanged,&c,
        [&](const QModelIndex &,const QModelIndex &,const QList<int> &roles) { if (roles.contains(progressRole)) ++progressChanges; });
    const auto progressResetConnection=QObject::connect(progressModel,&QAbstractItemModel::modelReset,&c,[&] { ++progressResets; });
    const int syncDownloads=requests(root,"GET /api/v1/books/files/101/download")+requests(root,"GET /api/v1/books/files/102/download");
    c.resetPresentationWork();
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }), "upload native reading position to empty server");
    require(c.presentationWork().uploadPreparations==1 && !c.presentationWork().remotePreparations && !c.presentationWork().conflictPreviews,
            "upload prepares only the outgoing action");
    double uploadedPercentage=0;
    require(epubPosition(file,nativeCfi(fakePosition),&uploadedPercentage) &&
            c.books()[0].toMap().value("readingProgress",-1).toDouble()==uploadedPercentage &&
            c.detail().value("readingProgress",-1).toDouble()==uploadedPercentage &&
            c.detail()["readStatus"].toMap()["status"]=="reading",
            "confirmed upload updates catalog and open details with server reading state");
    require(progressChanges==1 && !progressResets && c.bookModel()==progressModel,
            "progress update notifies its model role without resetting the library");
    QObject::disconnect(progressConnection); QObject::disconnect(progressResetConnection);
    require(c.syncSummary()["synced"].toInt()==1, "only confirmed sync contributes to success count");
    Client statusRestart(endpoint,root); require(waitForLibrary(statusRestart),"registry snapshot loaded");
    require(statusRestart.syncSummary()["synced"].toInt()==1, "confirmed status survives restart without a network session");
    require(statusRestart.books()[0].toMap().value("readingProgress",-1).toDouble()==uploadedPercentage,
            "synced percentage survives an offline restart");
    networkAvailable=false;
    require(!wait(c,[&] { c.syncFile(101); }) && c.syncBooks()[0].toMap()["state"]=="network", "explicit network refusal becomes waiting state");
    networkAvailable=true;
    require(wait(c,[&] { c.syncFile(101); }), "retry restores the confirmed state");
    require(QJsonDocument::fromJson(contents(scope+"/records/101.json")).object()["progress"].toObject()["localBase"]==nativeCfi(fakePosition), "persist agreed baseline");
    const int firstDownloads = requests(root, "GET /api/v1/books/files/101/download");
    c.resetPresentationWork();
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && requests(root, "GET /api/v1/books/files/101/download") == firstDownloads,
            "unchanged progress uses GET without downloading EPUB again");
    require(!c.presentationWork().uploadPreparations && !c.presentationWork().remotePreparations && !c.presentationWork().conflictPreviews,
            "equal positions prepare neither direction");
    const int beforeMetadataPuts=requests(root,"PUT /api/v1/reading-progress");
    write(fault,"detail_error");
    require(!wait(c,[&] { c.syncFile(101); }) && c.books()[0].toMap()["readingProgress"]==uploadedPercentage,
            "metadata refresh failure is visible and keeps the last displayed percentage");
    write(fault,"");
    require(wait(c,[&] { c.syncFile(101); }) && requests(root,"PUT /api/v1/reading-progress")==beforeMetadataPuts,
            "retry after metadata failure keeps the agreed position without another upload");
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/6/1)";
    const int beforeMovedDownload=requests(root,"GET /api/v1/books/files/101/download");
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }), "sync deliberate backwards reading without percentage ordering");
    require(c.books()[0].toMap().value("readingProgress",-1).toDouble()<uploadedPercentage &&
            c.detail()["readingProgress"]==c.books()[0].toMap()["readingProgress"],
            "backwards sync lowers both visible percentages");
    require(requests(root,"GET /api/v1/books/files/101/download")==beforeMovedDownload,
            "changed local position uploads without downloading EPUB");
    write(fault,"progress_remote");
    const auto beforeIncoming=c.books()[0].toMap()["readingProgress"];
    applyAllowed=false; opened=false; c.resetPresentationWork();
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }), "native write failure is not reported as synchronization success");
    const auto refusal = uiMessage("could_not_confirm_that_the_position_was_saved_retry_sync");
    const auto rejectedRecord = readObject(ClientWorkerCheck::scope(c) + "/records/101.json");
    require(c.status() == refusal.text() && rejectedRecord["syncStatus"].toObject()["message"] == refusal.toJson() &&
            rejectedRecord["progress"].toObject().contains("pending"),
            "a rejected native write keeps its localized error and the incoming intent");
    require(c.presentationWork().remotePreparations==1 && !c.presentationWork().uploadPreparations && !c.presentationWork().conflictPreviews,
            "incoming position prepares only the native action");
    require(c.books()[0].toMap()["readingProgress"]==beforeIncoming && c.detail()["readingProgress"]==beforeIncoming,
            "failed native apply does not publish incoming percentage as synced");
    Client pendingRestart(endpoint,root); require(waitForLibrary(pendingRestart),"registry snapshot loaded");
    pendingRestart.showDownloaded(true);
    require(pendingRestart.books()[0].toMap()["pendingProgress"].toBool(), "incoming position survives restart");
    fakeReader=ReaderFileState::Open;
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && appliedCfi.isEmpty(), "never apply incoming position to an open reader");
    require(c.syncBooks()[0].toMap()["state"]=="reader", "open reader has an actionable status");
    fakeReader=ReaderFileState::Unknown;
    require(!wait(c,[&] { c.syncFile(101); }) && c.syncBooks()[0].toMap()["state"]=="reader_unknown", "unknown reader is not described as definitely open");
    fakeReader=ReaderFileState::Closed;
    applyAllowed=true;
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && appliedCfi=="epubcfi(/6/2!/4/62/1)" && !opened,
            "retry saves pending incoming CFI without opening any book");
    require(!c.books()[0].toMap()["pendingProgress"].toBool(), "confirmed native write clears pending state");
    require(c.books()[0].toMap().value("readingProgress",-1).toDouble()==40 && c.detail().value("readingProgress",-1).toDouble()==40,
            "incoming sync updates catalog and open details from the confirmed server percentage");
    c.closeDetail();
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }), "acknowledge applied position without echo upload");
    write(fault,"progress_percentage_zero");
    require(wait(c,[&] { c.syncFile(101); }) && !c.books()[0].toMap()["readingProgress"].isNull() &&
            c.books()[0].toMap()["readingProgress"].toDouble()==0,
            "equal positions still refresh a changed server percentage including zero");
    write(fault,"progress_range");
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && appliedCfi=="epubcfi(/6/2!/4/42/1:0)" && !opened,
            "incoming server range saves a point without launching reader");
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) &&
            QJsonDocument::fromJson(contents(scope+"/records/101.json")).object()["progress"].toObject()["remoteBase"].toObject()["cfi"].toString().contains(','),
            "repeat sync preserves original server range without echo upload");
    fakeProfile="range-first-sync"; c.resetPresentationWork();
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/6/1)";
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && c.progressConflict(), "first sync with local point and remote range requires explicit choice");
    require(c.presentationWork().conflictPreviews==1 && !c.presentationWork().uploadPreparations && !c.presentationWork().remotePreparations,
            "conflict uses checked coordinates without preparing either write direction");
    require(wait(c,[&] { c.resolveProgress(false); }) && appliedCfi=="epubcfi(/6/2!/4/42/1:0)",
            "explicit range choice saves validated start");
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/8/1)";
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && !c.progressConflict(), "reading after incoming range uploads against original server baseline");
    fakeProfile="default";
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }), "same positions acknowledge current default profile");
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/10/1)";
    write(fault,"progress_other");
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && c.progressConflict(), "two changed sides create explicit conflict");
    const int conflictGets=requests(root,"GET /api/v1/reading-progress?fileId=101");
    c.dismissConflict(); networkAvailable=false;
    c.inspectConflict(101);
    require(waitUntil([&] { return !c.busy(); }), "offline conflict preparation completes");
    require(c.progressConflict() && c.conflictPositions().size()==2 && !c.conflictPositions()[0].toMap()["excerpt"].toString().isEmpty() &&
            requests(root,"GET /api/v1/reading-progress?fileId=101")==conflictGets, "saved conflict opens offline with local text context and no GET");
    const auto excerpt=c.conflictPositions()[0].toMap()["excerpt"];
    require(c.setLanguage("en") && !c.busy() && c.conflictPositions()[0].toMap()["excerpt"]==excerpt &&
            c.setLanguage("ru") && !c.busy(),"conflict translation reuses verified previews without a new file task");
    networkAvailable=true;
    const int revision=c.conflictRevision(), putsBeforeChoice=requests(root,"PUT /api/v1/reading-progress");
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/12/1)";
    require(!wait(c,[&] { c.resolveProgress(true); }) && c.progressConflict() && c.conflictRevision()>revision &&
            requests(root,"PUT /api/v1/reading-progress")==putsBeforeChoice, "changed explicit choice refreshes both variants without an automatic write");
    require(wait(c,[&] { c.resolveProgress(true); }) && !c.progressConflict(), "explicit local conflict choice rechecks and uploads");
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/12/1)";
    write(fault,"progress_metadata");
    require(wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && !c.progressConflict(), "server timestamp alone is not a competing reading position");
    fakeProfile="another-profile";
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/16/1)";
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && c.progressConflict(), "another native profile cannot reuse an agreed baseline");
    require(wait(c,[&] { c.resolveProgress(false); }) && !opened, "explicit server choice saves without launching reader");
    fakeProfile="default";
    blockedPath=file;
    require(!wait(c,[&] { c.syncAll(); }) && !c.progressConflict(), "batch continues after an open book without showing a blocking dialog");
    require(!c.books()[0].toMap()["syncResult"].toString().isEmpty() &&
            c.books()[1].toMap()["syncResult"].toString().contains("BookOrbit"), "batch exposes an independent result for each book");
    blockedPath.clear();
    require(wait(c,[&] { c.syncAll(); }), "batch retry reconciles both downloaded books");
    const QString untouched=QString::fromUtf8(contents(scope+"/records/102.json"));
    int otherGets=requests(root,"GET /api/v1/reading-progress?fileId=102");
    write(fault,"slow_progress");
    require(!wait(c,[&] {
        c.syncAll(); QTimer::singleShot(100,&c,[&] { c.stopSyncAfterCurrent(); });
    }) && c.syncBatch()["completed"].toInt()==1 && !c.busy() &&
        requests(root,"GET /api/v1/reading-progress?fileId=102")==otherGets &&
        QString::fromUtf8(contents(scope+"/records/102.json"))==untouched,
        "stop during GET finishes one file and preserves every unprocessed record");
    write(fault,"");
    auto stopBetween=QObject::connect(&c,&Client::syncBatchChanged,&c,[&] {
        if (c.syncBatch()["running"].toBool() && c.syncBatch()["completed"].toInt()==1) c.stopSyncAfterCurrent();
    });
    require(!wait(c,[&] { c.syncAll(); }) && requests(root,"GET /api/v1/reading-progress?fileId=102")==otherGets,
        "stop at the queued transition never starts the next file");
    QObject::disconnect(stopBetween);
    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/20/1)";
    const int progressPuts=requests(root,"PUT /api/v1/reading-progress");
    write(fault,"slow_confirm");
    require(!wait(c,[&] {
        c.syncAll(); QTimer::singleShot(100,&c,[&] { c.stopSyncAfterCurrent(); });
    }) && requests(root,"PUT /api/v1/reading-progress")==progressPuts+1 &&
        requests(root,"GET /api/v1/reading-progress?fileId=102")==otherGets &&
        !QJsonDocument::fromJson(contents(scope+"/records/101.json")).object()["progress"].toObject().contains("outgoing"),
        "stop after PUT still confirms the current file before returning");
    for (const QByteArray failure : {"uncertain_put", "lost_put_response"}) {
        fakePosition = failure == "uncertain_put" ? "pbr:/webkit?##epubcfi(/6/2!/4/22/1)"
                                                   : "pbr:/webkit?##epubcfi(/6/2!/4/24/1)";
        const QString get = "GET /api/v1/reading-progress?fileId=101", put = "PUT /api/v1/reading-progress";
        const auto progressOrder = [&] {
            QStringList result;
            const auto sent = progressPutFiles(root);
            int index = 0;
            for (const auto &entry : QJsonDocument::fromJson(contents(root+"/request-order.json")).array()) {
                const auto route = entry.toString();
                if (route == get || (route == put && sent.at(index++).contains(101))) result.append(route);
            }
            return result;
        };
        const auto beforeOrder = progressOrder();
        const int beforePuts = progressWrites(root,101);
        const int beforeGets = requests(root,get);
        write(fault,failure);
        require(!wait(c,[&] {
            c.syncAll(); QTimer::singleShot(0,&c,[&] { c.stopSyncAfterCurrent(); });
        }) && QJsonDocument::fromJson(contents(scope+"/records/101.json")).object()["progress"].toObject().contains("outgoing") &&
            c.syncBooks()[0].toMap()["state"]=="uncertain" &&
            progressWrites(root,101)==beforePuts+1 && requests(root,get)==beforeGets+1 &&
            progressOrder().mid(beforeOrder.size())==QStringList{get,put},
            "uncertain accepted PUT is sent once and preserves its recovery intent");
        write(fault,"");
        require(wait(c,[&] { c.syncAll(); }) && progressWrites(root,101)==beforePuts+1 &&
            requests(root,get)==beforeGets+2 &&
            progressOrder().mid(beforeOrder.size())==QStringList{get,put,get} &&
            !QJsonDocument::fromJson(contents(scope+"/records/101.json")).object()["progress"].toObject().contains("outgoing"),
            "fresh GET confirms an accepted uncertain PUT and clears outgoing without replay");
    }
    auto stopLast=QObject::connect(&c,&Client::syncBatchChanged,&c,[&] {
        if (c.syncBatch()["running"].toBool() && c.syncBatch()["completed"].toInt()==2) c.stopSyncAfterCurrent();
    });
    require(!wait(c,[&] { c.syncAll(); }) && c.syncBatch()["completed"].toInt()==2 && c.status().contains("пользователем"),
        "stop on the last file keeps its confirmed result and reports the requested stop");
    QObject::disconnect(stopLast);
    otherGets=requests(root,"GET /api/v1/reading-progress?fileId=102"); write(fault,"relogin");
    require(!wait(c,[&] { c.syncAll(); }) && !c.authenticated() && requests(root,"GET /api/v1/reading-progress?fileId=102")==otherGets &&
        c.status().contains("войдите снова"),"authorization loss stops the sync queue without starting the next file");
    require(wait(c,[&] { c.login(c.server(),"demo","demo"); }),"restore session after sync authorization stop");
    c.setUiContext("sync"); require(wait(c,[&] { c.syncAll(); }),"prepare successful sync feedback");
    require(c.feedback()["context"]=="sync" && !c.feedback()["text"].toString().isEmpty(),"structured feedback carries its operation context");
    c.setUiContext("connection"); require(c.feedback()["text"].toString().isEmpty(),"successful sync feedback clears on leaving its context");


    fakePosition="pbr:/webkit?##epubcfi(/6/2!/4/18/1)";
    const int beforePagePuts = requests(root, "PUT /api/v1/reading-progress");
    write(fault,"progress_page");
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && c.status().contains("страниц") &&
            requests(root, "PUT /api/v1/reading-progress") == beforePagePuts,
            "server page number blocks outgoing PUT and remains intact on retry");
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && c.status().contains("страниц") &&
            requests(root, "PUT /api/v1/reading-progress") == beforePagePuts,
            "server page number survives blocked upload");
    write(fault,"progress_page_conflict");
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && c.progressConflict(), "page-number record can still require explicit conflict choice");
    require(!wait(c,[&] { c.resolveProgress(true); }) && c.status().contains("страниц") &&
            requests(root, "PUT /api/v1/reading-progress") == beforePagePuts,
            "explicit local choice cannot erase remote page number");
    write(fault,"changed");
    const int beforeChangedPuts=requests(root,"PUT /api/v1/reading-progress");
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && c.progressConflict(), "ordinary sync trusts downloaded identity until a full check");
    require(requests(root,"GET /api/v1/books/files/101/download")+requests(root,"GET /api/v1/books/files/102/download")==syncDownloads,
            "first, incoming, changed, conflict and batch progress checks never download books");
    const QByteArray beforeCheck=contents(scope+"/records/101.json"), beforeFile=contents(file);
    const auto beforeRecord=QJsonDocument::fromJson(beforeCheck).object();
    const QString beforeApplied=appliedCfi;
    const int beforeProgressGets=requests(root,"GET /api/v1/reading-progress?fileId=101")+requests(root,"GET /api/v1/reading-progress?fileId=102");
    require(!wait(c,[&] { c.verifyLibrary(); }) && c.status().contains("совпало: 1; отличается: 1; ошибок: 0"), "full check counts files and detects changed server content");
    auto checkedRecord=QJsonDocument::fromJson(contents(scope+"/records/101.json")).object();
    require(checkedRecord["remoteFileChanged"].toBool() && checkedRecord["progress"]==beforeRecord["progress"] &&
            checkedRecord["sha256"]==beforeRecord["sha256"] && contents(file)==beforeFile && appliedCfi==beforeApplied &&
            requests(root,"GET /api/v1/reading-progress?fileId=101")+requests(root,"GET /api/v1/reading-progress?fileId=102")==beforeProgressGets &&
            requests(root,"PUT /api/v1/reading-progress")==beforeChangedPuts,
            "verification preserves books and progress and never calls progress API");
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && c.status().contains("приостановлен"), "known mismatch blocks progress before network access");
    Client mismatchRestart(endpoint,root); require(waitForLibrary(mismatchRestart),"registry snapshot loaded");
    require(mismatchRestart.books()[0].toMap()["remoteFileChanged"].toBool() &&
            wait(mismatchRestart,[&] { mismatchRestart.restoreSession(); }), "mismatch survives restart and login");
    opened=false;
    require(wait(mismatchRestart,[&] { mismatchRestart.open(0); }) && opened, "known server mismatch still permits local reading");
    require(!wait(mismatchRestart,[&] { mismatchRestart.syncFile(mismatchRestart.books().first().toMap()["fileId"].toInt()); }) && mismatchRestart.status().contains("приостановлен"), "restarted client blocks incoming and outgoing progress for mismatched file");
    write(fault,"");
    require(wait(c,[&] { c.verifyLibrary(); }) && !c.books()[0].toMap()["remoteFileChanged"].toBool() &&
            c.status().contains("совпало: 2"), "matching full check clears durable mismatch");
    write(fault,"changed");
    require(!wait(c,[&] { c.verifyLibrary(); }), "mark mismatch for explicit download repair");
    write(fault,"");
    require(wait(c,[&] { c.download(0); }) && c.localFile(0)==file &&
            !c.books()[0].toMap()["remoteFileChanged"].toBool() &&
            QJsonDocument::fromJson(contents(scope+"/records/101.json")).object()["progress"]==beforeRecord["progress"],
            "already-downloaded early return clears mismatch and preserves progress");
    for (const auto mode : {"missing_remote","truncated","html_error"}) {
        write(fault,mode);
        require(!wait(c,[&] { c.verifyLibrary(); }) && !c.books()[0].toMap()["remoteFileChanged"].toBool(), "HTTP and incomplete or invalid responses are errors, not mismatches");
        require(!c.books()[1].toMap()["syncResult"].toString().isEmpty(), "verification continues to next file after errors");
    }
    write(fault,"");
    const int missingDownloads=requests(root,"GET /api/v1/books/files/101/download");
    require(QFile::rename(file,file+".saved"), "temporarily remove local book");
    require(!wait(c,[&] { c.verifyLibrary(); }) && requests(root,"GET /api/v1/books/files/101/download")==missingDownloads,
            "missing local file is reported without remote download");
    require(QFile::rename(file+".saved",file), "restore local book");
    auto corrupt=beforeFile; corrupt[corrupt.size()-1]=char(corrupt.at(corrupt.size()-1)^1); write(file,corrupt);
    require(!wait(c,[&] { c.verifyLibrary(); }) && requests(root,"GET /api/v1/books/files/101/download")==missingDownloads,
            "same-size local corruption is reported without remote download");
    write(file,beforeFile);
    const QString verificationRecordPath=scope+"/records/101.json";
    require(QFile::rename(verificationRecordPath,verificationRecordPath+".saved") && QDir().mkdir(verificationRecordPath), "inject verification record save failure");
    write(fault,"changed");
    require(!wait(c,[&] { c.verifyLibrary(); }) && c.status().contains("ошибок: 1") &&
            c.books()[0].toMap()["remoteFileChanged"].toBool(), "failed mismatch persistence reports error and blocks in-memory progress");
    require(QDir().rmdir(verificationRecordPath) && QFile::rename(verificationRecordPath+".saved",verificationRecordPath), "restore verification record storage");
    write(fault,"");
    require(wait(c,[&] { c.verifyLibrary(); }), "verification recovers after storage failure");
    checkVerificationCancellation(c, root);
    for (const auto mode : {"slow","slow_refresh"}) {
        write(fault,mode);
        const auto previousResult=c.books()[0].toMap()["syncResult"];
        const int nextDownloads=requests(root,"GET /api/v1/books/files/102/download");
        require(!wait(c,[&] { c.verifyLibrary(); QTimer::singleShot(150,&c,&Client::cancelLibraryVerification); }) &&
                !c.busy() && !c.verifyingLibrary() && c.status().contains("не проверено: 2") &&
                c.books()[0].toMap()["syncResult"]==previousResult &&
                requests(root,"GET /api/v1/books/files/102/download")==nextDownloads,
                "cancel transfer or token refresh leaves current and remaining files unchecked");
        QEventLoop settle; QTimer::singleShot(600,&settle,&QEventLoop::quit); settle.exec();
    }
    write(fault,"renew");
    require(wait(c,[&] { c.verifyLibrary(); }) && c.authenticated(), "full verification renews token and resumes the same file");
    write(fault,"relogin");
    const int authNextDownloads=requests(root,"GET /api/v1/books/files/102/download");
    require(!wait(c,[&] { c.verifyLibrary(); }) && !c.authenticated() && c.status().contains("не проверено: 1") &&
            requests(root,"GET /api/v1/books/files/102/download")==authNextDownloads, "lost authorization stops remaining verification queue");
    require(wait(c,[&] { c.login(c.server(), "demo","demo"); }), "restore synthetic login after verification auth failure");
    write(fault,"");
    networkAvailable=false;
    require(!wait(c,[&] { c.syncFile(c.books().first().toMap()["fileId"].toInt()); }) && !c.busy(), "network failure leaves durable progress available for retry");
    networkAvailable=true;
    require(c.setDiagnosticLogging(true) && c.diagnosticLogPath()==root+"/diagnostic.log", "diagnostics stay in application directory");
    {
        const QString marker = "exclude-from-diagnostics";
        const QString url = "https://" + marker + "@example.test/file?key=" + marker + "#" + marker;
        c.logDiagnostic("filter.check", {{"url", url}, {"source", url}, {"http", 200},
            {"response", marker}, {"authorization", marker}, {"refreshToken", marker},
            {"device", QJsonObject{{"firmware", "test"}, {"username", marker}}},
            {"detail", QJsonObject{{"body", marker}}}});
        const auto line = contents(c.diagnosticLogPath()).trimmed().split('\n').last();
        const auto entry = QJsonDocument::fromJson(line).object();
        require(!line.contains(marker.toUtf8()) && entry["event"] == "filter.check" &&
                entry["url"] == "https://example.test/file" && entry["source"] == entry["url"] &&
                entry["device"].toObject()["firmware"] == "test" && entry["http"] == 200,
                "diagnostics keep selected metadata and omit credentials, bodies and signed URL parameters");
    }
    fakePosition.clear();
    fakeReader = ReaderFileState::Open;
    require(!wait(c, [&] { c.download(0); }) && c.localFile(0) == file, "open reader blocks replacement");
    fakeReader = ReaderFileState::Unknown;
    require(!wait(c, [&] { c.download(0); }) && c.localFile(0) == file, "unknown reader state blocks replacement");
    fakeReader = ReaderFileState::Closed;
    QEventLoop covers;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &covers, [&] { if (!c.coverUrl(1).isEmpty() && !c.coverUrl(2).isEmpty()) covers.quit(); });
    poll.start(20); QTimer::singleShot(10000, &covers, &QEventLoop::quit); covers.exec();
    require(!c.coverUrl(1).isEmpty() && !c.coverUrl(2).isEmpty() && c.coverUrl(3).isEmpty(), "covers cached; absent cover stays empty");
    const int cachedCoverRequests=requests(root,"GET /api/v1/books/1/thumbnail");
    require(wait(c,[&] { c.refresh(1); }) && wait(c,[&] { c.refresh(0); }) &&
            requests(root,"GET /api/v1/books/1/thumbnail")==cachedCoverRequests,
            "catalog page change reuses versioned cover without a second GET");
    write(fault,"cover_unknown");
    require(wait(c,[&] { c.refresh(0); }), "catalog with unknown cover version");
    QEventLoop unknownCover;
    QTimer unknownPoll;
    QObject::connect(&unknownPoll,&QTimer::timeout,&unknownCover,[&] {
        if (requests(root,"GET /api/v1/books/1/thumbnail")>cachedCoverRequests) unknownCover.quit();
    });
    unknownPoll.start(20); QTimer::singleShot(10000,&unknownCover,&QEventLoop::quit); unknownCover.exec();
    require(requests(root,"GET /api/v1/books/1/thumbnail")>cachedCoverRequests,
            "unknown cover version triggers online recheck");
    write(fault, "cover_removed");
    require(wait(c, [&] { c.refresh(0); }) && c.coverUrl(1).isEmpty() && !QFile::exists(scope+"/cover-1.png"), "removed cover deletes cached image");
    write(fault, "cover_changed");
    require(wait(c, [&] { c.refresh(0); }), "changed cover catalog");
    QEventLoop changedCover;
    QTimer changedPoll;
    QObject::connect(&changedPoll, &QTimer::timeout, &changedCover, [&] { if (!c.coverUrl(1).isEmpty()) changedCover.quit(); });
    changedPoll.start(20); QTimer::singleShot(10000, &changedCover, &QEventLoop::quit); changedCover.exec();
    require(!c.coverUrl(1).isEmpty(), "changed cover fetched after invalidation");
    const int before404=requests(root,"GET /api/v1/books/1/thumbnail");
    write(fault,"cover_404");
    require(wait(c,[&] { c.refresh(0); }), "catalog still advertises unavailable cover");
    QEventLoop missingCover;
    QTimer missingPoll;
    QObject::connect(&missingPoll,&QTimer::timeout,&missingCover,[&] { if (c.coverUrl(1).isEmpty()) missingCover.quit(); });
    missingPoll.start(20); QTimer::singleShot(10000,&missingCover,&QEventLoop::quit); missingCover.exec();
    require(c.coverUrl(1).isEmpty() && !QFile::exists(scope+"/cover-1.png") &&
            requests(root,"GET /api/v1/books/1/thumbnail")>before404,
            "thumbnail 404 deletes cached cover");
    write(fault, "");
    require(wait(c, [&] { c.refresh(0, "no such title"); }), "empty search");
    require(c.books().isEmpty(), "empty catalog shown");
    c.showDownloaded(true);
    require(c.books().size() == 2 && !c.localFile(0).isEmpty(), "downloads independent of search");
    write(scope+"/cover-999.png", "stale");
    write(scope+"/cover-other.png", "keep");
    require(wait(c, [&] { c.refresh(0, "no such title"); }) &&
            !QFile::exists(scope+"/cover-999.png") && QFile::exists(scope+"/cover-other.png"), "cover cleanup touches only owned unreferenced names");
    c.showDownloaded(true);
    write(fault, "slow");
    require(!wait(c, [&] { c.download(0); QTimer::singleShot(200, &c, [&] { c.cancelDownload(); }); }), "cancel active download");
    require(QString::fromLatin1(QCryptographicHash::hash(contents(file), QCryptographicHash::Sha256).toHex()) == original, "cancel preserves previous EPUB");
    fakeReader = ReaderFileState::Closed;
    require(!wait(c, [&] { c.download(0); QTimer::singleShot(200, &c, [] { fakeReader = ReaderFileState::Open; }); }) &&
            c.localFile(0) == file, "reader opening during transfer blocks promotion");
    fakeReader = ReaderFileState::Closed;
    write(fault, "truncated");
    require(!wait(c, [&] { c.download(0); }) && c.canRetry(), "failed download offers retry");
    write(fault, "");
    require(wait(c, [&] { c.retry(); }), "retry succeeds");
    require(c.localFile(0) == file, "identical redownload keeps file identity");
    const auto progressBeforeRepair = QJsonDocument::fromJson(contents(scope+"/records/101.json")).object()["progress"].toObject();
    require(c.books()[0].toMap()["downloaded"].toBool(),"warm presentation before external same-size corruption");
    write(file, QByteArray(contents(file).size(), 'x'));
    const int corruptedPuts=requests(root,"PUT /api/v1/reading-progress");
    require(!wait(c,[&] { c.syncFile(101); }) && requests(root,"PUT /api/v1/reading-progress")==corruptedPuts,
            "fresh digest check blocks sync before refreshing the cached presentation");
    const QString damagedRecord=scope+"/records/101.json";
    require(QFile::rename(damagedRecord,damagedRecord+".held") && QDir().mkdir(damagedRecord),"inject damaged-record save failure");
    require(!wait(c,[&] { c.open(0); }),"opening rejects a corrupted file even when saving its invalid state fails");
    require(c.localFile(0).isEmpty() && c.books().size() == 2 && c.books()[0].toMap()["needsRepair"].toBool(), "corruption preserves library entry with repair action");
    require(QDir().rmdir(damagedRecord) && QFile::rename(damagedRecord+".held",damagedRecord),"restore record after in-memory damage notification");
    require(wait(c, [&] { c.download(0); }), "redownload repairs corruption");
    const auto repaired = c.localFile(0);
    require(!repaired.isEmpty() && repaired != file, "repair switches to a new EPUB path");
    require(QJsonDocument::fromJson(contents(scope+"/records/101.json")).object()["progress"].toObject()==progressBeforeRepair,
            "same-hash repair retains durable progress journal");
    const auto recordPath = scope+"/records/101.json";
    require(QFile::rename(recordPath,recordPath+".saved") && QDir().mkdir(recordPath),
            "inject record failure before changed-content replacement");
    write(fault, "changed");
    require(!wait(c,[&] { c.download(0); }) && c.localFile(0)==repaired,
            "failed changed-content record write keeps previous EPUB");
    require(QDir().rmdir(recordPath) && QFile::rename(recordPath+".saved",recordPath),
            "restore record before restart checkpoint");
    Client beforeReplacement(endpoint,root); require(waitForLibrary(beforeReplacement),"registry snapshot loaded");
    require(waitForMaintenance(beforeReplacement),"failed replacement recovery settles before retry");
    require(QJsonDocument::fromJson(contents(recordPath)).object()["progress"].toObject()==progressBeforeRepair &&
            !beforeReplacement.localFile(0).isEmpty(),
            "restart between failed and completed replacement keeps same-EPUB progress");
    require(wait(c, [&] { c.download(0); }) && c.localFile(0) != repaired, "changed EPUB under same ID gets a new path");
    const auto changedFile = c.localFile(0);
    require(!QJsonDocument::fromJson(contents(scope+"/records/101.json")).object().contains("progress"),
            "changed EPUB starts without previous progress journal");
    require(QFile::exists(changedFile) && !QFile::exists(repaired), "old closed version cleaned after switch");
    require(QFile::rename(recordPath, recordPath+".saved") && QDir().mkdir(recordPath), "inject metadata write failure");
    write(fault, "");
    require(!wait(c, [&] { c.download(0); }) && c.localFile(0) == changedFile, "failed metadata write preserves current EPUB");
    require(QDir().rmdir(recordPath) && QFile::rename(recordPath+".saved", recordPath), "restore metadata record");
    Client afterFailure(endpoint, root); require(waitForLibrary(afterFailure),"registry snapshot loaded");
    require(waitForMaintenance(afterFailure),"metadata failure recovery settles");
    afterFailure.showDownloaded(true);
    require(!afterFailure.localFile(0).isEmpty(), "restart after metadata failure keeps previous book");
    const QString orphan = scope+"/101-"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".epub";
    write(orphan, "orphan");
    const QString orphanPart = scope+"/101-"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".part";
    write(orphanPart, "partial");
    write(orphanPart+".ABC123", "partial temporary");
    const QString firstOrphan = scope+"/999-"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".epub";
    const QString pdfOrphan = scope+"/998-"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".pdf";
    const QString legacyOrphan = scope+"/997.epub";
    write(firstOrphan, "first interrupted download"); write(pdfOrphan, "%PDF-old"); write(legacyOrphan, "unproven legacy file");
    Client afterCrash(endpoint, root); require(waitForLibrary(afterCrash),"registry snapshot loaded");
    require(waitForMaintenance(afterCrash),"restart transfer cleanup completes before checking orphans");
    require(!QFile::exists(orphan) && !QFile::exists(orphanPart) && !QFile::exists(orphanPart+".ABC123"),
            "restart removes only owned unreferenced versions and partial downloads");
    require(!QFile::exists(firstOrphan) && !QFile::exists(pdfOrphan) && QFile::exists(legacyOrphan),
            "cleanup removes first-download and non-EPUB UUID orphans but preserves unproven legacy files");
    require(QFile::rename(recordPath, recordPath+".saved"), "save record before corruption test");
    write(recordPath, "{");
    Client badRecord(endpoint, root); require(waitForLibrary(badRecord),"registry snapshot loaded");
    require(QFile::exists(changedFile), "invalid record never deletes an EPUB");
    auto incomplete = QJsonDocument::fromJson(contents(recordPath+".saved")).object();
    incomplete.remove("sha256");
    write(recordPath, QJsonDocument(incomplete).toJson());
    Client incompleteRecord(endpoint, root); require(waitForLibrary(incompleteRecord),"registry snapshot loaded");
    require(QFile::exists(changedFile), "incomplete record never deletes an EPUB");
    require(QFile::remove(recordPath) && QFile::rename(recordPath+".saved", recordPath), "restore record after corruption test");
    const QString transfers = scope+"/transfers";
    require(QDir().rename(transfers, transfers+".saved"), "save transfer directory before failure test");
    write(transfers, "blocked"); write(fault, "");
    require(!wait(c, [&] { c.download(0); }) && c.localFile(0) == changedFile,
            "journal persistence failure keeps previous book and blocks promotion");
    require(QFile::remove(transfers) && QDir().rename(transfers+".saved", transfers), "restore transfer directory");
    write(fault, "expired");
    require(!wait(c, [&] { c.download(0); }) && !c.authenticated(), "download 401 expires session");
    write(fault, "");
    require(wait(c, [&] { c.login(c.server(), "demo", "demo"); }), "login after expiry");
    write(fault, "error");
    require(!wait(c, [&] { c.refresh(0, ""); }) && c.canRetry() && c.books().size()==3, "catalog outage preserves previous page and offers retry");
    write(fault, "");
    require(wait(c, [&] { c.retry(); }), "catalog retry succeeds");
    require(wait(c, [&] { c.logout(); }), "server logout completes");
    require(!c.authenticated() && !c.hasSavedSession() && !QFile::exists(sessionFile) && c.books().size() == 2,
            "logout clears saved credentials and keeps downloads");
    require(wait(c, [&] { c.login(c.server(), "demo", "demo"); }), "new session after logout");
    write(fault, "always401");
    require(!wait(c, [&] { c.refresh(); }) && !c.authenticated(), "persistent 401 stops after one renewal");
    write(fault, "");
    require(wait(c, [&] { c.login(c.server(), "demo", "demo"); }), "new session after rejected renewal");
    for (int operation = 0; operation < 3; ++operation) {
        const int renewals = requests(root, "POST /api/v1/auth/refresh");
        write(fault, "always401");
        require(!wait(c, [&] {
            if (operation == 0) c.refresh();
            else if (operation == 1) c.download(0);
            else c.verifyLibrary();
        }) && !c.authenticated() && !c.hasSavedSession() && !QFile::exists(sessionFile) &&
            requests(root, "POST /api/v1/auth/refresh") == renewals+1,
            "final 401 clears stored session after one successful renewal for every request path");
        write(fault, "");
        require(wait(c, [&] { c.login(c.server(), "demo", "demo"); }), "manual login works after final 401");
    }
    write(fault, "bad_auth");
    require(!wait(c, [&] { c.login(c.server(), "demo", "demo"); }) && !c.authenticated() &&
            !c.hasSavedSession() && !QFile::exists(sessionFile), "invalid credentials response removes stale saved session");
    write(fault, "");
    require(wait(c, [&] { c.login(c.server(), "demo", "demo"); }), "manual login works after malformed credentials");
    QEventLoop finalCover;
    auto coverConnection = QObject::connect(&c, &Client::coversChanged, &finalCover, [&] {
        if (!c.coverUrl(1).isEmpty()) finalCover.quit();
    });
    QTimer::singleShot(10000, &finalCover, &QEventLoop::quit);
    if (c.coverUrl(1).isEmpty()) finalCover.exec();
    QObject::disconnect(coverConnection);
    require(!c.coverUrl(1).isEmpty(), "cover finishes before testing logout persistence");
    require(QJsonDocument::fromJson(contents(scope+"/cover-index.json")).object().contains("1"),
            "cover index reaches disk once the cover queue drains");
    write(fault, "error");
    require(!wait(c, [&] { c.logout(); }) && !c.authenticated() && c.status().contains("не подтверждён"), "failed server logout still clears local credentials");
    write(fault, "");
    require((c.configure("https://books.example.test/", "alice") && waitForLibrary(c)), "save non-demo account without network");
    require(c.books().isEmpty() && c.coverUrl(1).isEmpty(), "account isolation includes covers");
    Client restarted(endpoint, root); require(waitForLibrary(restarted),"registry snapshot loaded");
    require(restarted.username() == "alice" && restarted.server() == "https://books.example.test" && !restarted.authenticated(), "restart restores selected account without token");
    restarted.selectAccount(0); require(waitForLibrary(restarted),"selected account registry loaded");
    require(restarted.books().size() == 2 && !restarted.localFile(0).isEmpty() && !restarted.coverUrl(1).isEmpty(), "offline account selection restores books and covers");
    const auto settings = contents(root+"/accounts.json");
    require(!settings.contains("password") && !settings.contains("Token") && !settings.contains("local-development-only"), "settings contain no credentials");
    // A partial migration keeps the old registry and resumes on the next launch.
    const QString legacyRoot = root+"/legacy-check";
    const QString legacyScope = legacyRoot+"/"+QFileInfo(scope).fileName();
    require(QDir().mkpath(legacyScope+"/records"), "create isolated legacy account");
    QJsonObject legacyRecords;
    for (int id : {101, 102}) {
        const auto saved = QJsonDocument::fromJson(contents(scope+"/records/"+QString::number(id)+".json")).object();
        auto old = saved;
        old.remove("filename");
        if (id == 102) old.remove("book");
        legacyRecords[QString::number(id)] = old;
        require(QFile::copy(scope+"/"+saved["filename"].toString(), legacyScope+"/"+QString::number(id)+".epub"), "copy legacy EPUB");
    }
    write(legacyScope+"/downloads.json", QJsonDocument(legacyRecords).toJson());
    require(QDir().mkdir(legacyScope+"/records/102.json"), "inject interrupted migration");
    write(legacyRoot+"/accounts.json", QJsonDocument(QJsonObject{{"accounts", QJsonArray{QJsonObject{{"server",endpoint.toString()},{"username","demo"}}}},{"selected",0}}).toJson());
    Client partial(endpoint, legacyRoot); require(waitForLibrary(partial),"registry snapshot loaded");
    partial.showDownloaded(true);
    require(partial.books().size() == 2 && !partial.localFile(0).isEmpty() && QFile::exists(legacyScope+"/downloads.json"), "partial migration keeps legacy data");
    require(QDir().rmdir(legacyScope+"/records/102.json"), "clear migration fault");
    require(QDir().mkdir(legacyScope+"/downloads-v1.json"), "inject backup rename failure");
    const QString migrationOrphan = legacyScope+"/999-"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".epub";
    write(migrationOrphan,"defer cleanup until migration backup succeeds");
    Client beforeBackup(endpoint, legacyRoot); require(waitForLibrary(beforeBackup),"registry snapshot loaded");
    beforeBackup.showDownloaded(true);
    require(beforeBackup.books().size() == 2 && QFile::exists(legacyScope+"/records/101.json") &&
            QFile::exists(legacyScope+"/records/102.json") && QFile::exists(legacyScope+"/downloads.json"),
            "restart after all records written keeps old registry until backup succeeds");
    require(QFile::exists(migrationOrphan), "failed migration backup blocks cleanup");
    require(QDir().rmdir(legacyScope+"/downloads-v1.json"), "clear backup rename fault");
    Client legacy(endpoint, legacyRoot); require(waitForLibrary(legacy),"registry snapshot loaded");
    legacy.showDownloaded(true);
    require(legacy.books().size() == 2 && !legacy.localFile(0).isEmpty() &&
            QFile::exists(legacyScope+"/downloads-v1.json") && !QFile::exists(legacyScope+"/downloads.json"), "migration resumes and keeps backup");
    require(waitUntil([&] { return !QFile::exists(migrationOrphan); }), "completed migration permits owned orphan cleanup");
    const QString manyRoot = root+"/many-check";
    const QString manyScope = manyRoot+"/"+QFileInfo(scope).fileName();
    require(QDir().mkpath(manyScope+"/records"), "create large isolated library");
    qint64 aggregate = 0;
    bool allWrote = true;
    for (int id=1000; id<2200; ++id) {
        const QJsonObject book{{"id", id}, {"title", QString(2000, 'T')},
                               {"selectedFile", QJsonObject{{"id", id}, {"sizeBytes", QJsonValue::Null}}}};
        const QJsonObject record{{"bookId", id}, {"fileId", id}, {"filename", QString::number(id)+".epub"},
                                 {"sha256", QString(64, 'a')}, {"bytes", 1}, {"book", book}};
        const QString name = manyScope+"/records/"+QString::number(id)+".json";
        const auto data = QJsonDocument(record).toJson();
        QFile output(name);
        if (!output.open(QIODevice::WriteOnly) || output.write(data) != data.size()) { allWrote = false; break; }
        output.close();
        aggregate += QFileInfo(name).size();
    }
    require(allWrote, "write large library records");
    require(aggregate > 2*1024*1024, "per-book records exceed old aggregate limit");
    write(manyRoot+"/accounts.json", QJsonDocument(QJsonObject{{"accounts", QJsonArray{QJsonObject{{"server",endpoint.toString()},{"username","demo"}}}},{"selected",0}}).toJson());
    Client many(endpoint, manyRoot); require(waitForLibrary(many),"registry snapshot loaded");
    many.showDownloaded(true);
    require(many.books().size() == 1200, "large downloaded list remains available");
    const QString searchRoot=root+"/search-check",searchScope=searchRoot+"/"+QFileInfo(scope).fileName();
    require(QDir().mkpath(searchScope+"/records"),"create isolated search library");
    const QString searchEpub=root+"/compressed.epub";
    const QString searchDigest=QString::fromLatin1(QCryptographicHash::hash(contents(searchEpub),QCryptographicHash::Sha256).toHex());
    for (int i=1;i<=100;++i) {
        const int id=3000+i;
        const QJsonObject variant{{"id",id},{"format","epub"},{"role","content"},{"sizeBytes",QFileInfo(searchEpub).size()}};
        const QJsonObject book{{"id",i},{"title",i==1 ? "Ёлка C++ % ? e\u0301" : QString("Книга %1").arg(i,3,10,QChar('0'))},
            {"authors",QJsonArray{QJsonObject{{"name",i==2 ? "Анна ТЕСТ" : "Автор"}}}},
            {"seriesName",i==3 ? "Лунная СЕРИЯ" : ""},{"files",QJsonArray{variant}},{"selectedFile",variant}};
        require(QFile::copy(searchEpub,searchScope+"/"+QString::number(id)+".epub"),"copy controlled local EPUB");
        write(searchScope+"/records/"+QString::number(id)+".json",QJsonDocument(QJsonObject{{"fileId",id},{"bookId",i},
            {"bytes",QFileInfo(searchEpub).size()},{"sha256",searchDigest},{"book",book}}).toJson());
    }
    write(searchRoot+"/accounts.json",contents(root+"/accounts.json"));
    Client searchClient(endpoint,searchRoot); require(waitForLibrary(searchClient),"registry snapshot loaded"); searchClient.showDownloaded(true);
    const int beforeLocal=requests(root,"POST /api/v1/books/query");
    for (const auto &query:QStringList{"ёлКа","C++","%","?","é"}) {
        searchClient.searchDownloaded(query); require(searchClient.books().size()==1,"Unicode and literal punctuation search");
    }
    searchClient.searchDownloaded("анна тест"); require(searchClient.books().size()==1,"local author search folds Cyrillic case");
    searchClient.searchDownloaded("лунная серия"); require(searchClient.books().size()==1,"local series search");
    searchClient.searchDownloaded("missing"); require(searchClient.books().isEmpty(),"empty local search result");
    searchClient.searchDownloaded(""); searchClient.setLocalSort("author");
    require(searchClient.books().size()==100 && requests(root,"POST /api/v1/books/query")==beforeLocal,"100-book search and sort never request network");
    opened=false; networkAvailable=false;
    require(wait(searchClient,[&] { searchClient.openFile(3001); }) && opened,"stable file ID opens after sorting without network");
    networkAvailable=true;
    searchClient.setDiagnosticLogging(true); searchClient.setLocalSort("title");
    Client searchRestart(endpoint,searchRoot); require(waitForLibrary(searchRestart),"registry snapshot loaded");
    require(searchRestart.localSort()=="title" && searchRestart.diagnosticLogging(),"sort persists without overwriting other settings");
    searchClient.searchDownloaded("Ёлка"); searchClient.showDownloaded(true);
    require(searchClient.localQuery()=="Ёлка","query survives tab transitions within session");
    (searchClient.configure(endpoint.toString(),"other") && waitForLibrary(searchClient));
    require(searchClient.localQuery().isEmpty() && searchClient.recentBook().isEmpty() && searchClient.books().isEmpty(),"account switch resets query and native recents");
    const QString folderRoot = root+"/folder-check";
    const QString destination = "/mnt/ext1/books/folder-check-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString first = destination+"/Первая папка", second = destination+"/Вторая папка";
    require(QDir().mkpath(first) && QDir().mkpath(second), "create download destinations with Cyrillic and spaces");
    const QString publicRoot = "/mnt/ext1/books/default-check-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    Client defaultLocation(endpoint, publicRoot, nullptr, false); require(waitForLibrary(defaultLocation),"registry snapshot loaded");
    require(defaultLocation.downloadDirectory() == publicRoot, "device data folder is the readable default destination");
    const QString appRoot = "/mnt/ext1/applications/bookorbit-check-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    Client appLocation(endpoint, appRoot, nullptr, false); require(waitForLibrary(appLocation),"registry snapshot loaded");
    require(appLocation.downloadDirectory() == "/mnt/ext1/books" &&
            (appLocation.configure("https://books.example.test", "demo") && waitForLibrary(appLocation)) &&
            appLocation.setDownloadDirectory(first) &&
            QFile::exists(appRoot+"/accounts.json") && QFile::exists(appRoot+"/preferences.json"),
            "application settings are saved outside the book directory");
    Client reopenedApp(endpoint, appRoot); require(waitForLibrary(reopenedApp),"registry snapshot loaded");
    require(reopenedApp.downloadDirectory() == first && reopenedApp.accounts().size() == 1,
            "application settings survive restart");
    Client folders(endpoint, folderRoot, nullptr, false); require(waitForLibrary(folders),"registry snapshot loaded");
    require(folders.setDiagnosticLogging(true) && folders.diagnosticLogging() &&
            contents(folders.diagnosticLogPath()).contains("diagnostics enabled"), "diagnostic logging is opt-in");
    require(wait(folders, [&] { folders.login(folders.server(), "demo", "demo"); }), "folder check login");
    const auto loggedRefreshBefore=QJsonDocument::fromJson(contents(ClientWorkerCheck::scope(folders)+"/session.json")).object()["refreshToken"].toString().toUtf8();
    write(fault,"renew");
    require(wait(folders,[&] { folders.refresh(); }),"exercise token refresh while diagnostics are enabled");
    const auto loggedRefreshAfter=QJsonDocument::fromJson(contents(ClientWorkerCheck::scope(folders)+"/session.json")).object()["refreshToken"].toString().toUtf8();
    const auto diagnosticBytes=contents(folders.diagnosticLogPath());
    require(!loggedRefreshBefore.isEmpty() && !loggedRefreshAfter.isEmpty() &&
        !diagnosticBytes.contains("local-development-only") && !diagnosticBytes.contains(loggedRefreshBefore) &&
        !diagnosticBytes.contains(loggedRefreshAfter) && !diagnosticBytes.contains("Bearer ") && !diagnosticBytes.contains("demo"),
        "login and refresh diagnostics omit access token, both refresh tokens and credentials");
    require(wait(folders, [&] { folders.download(0); }), "download before choosing folder");
    const QString beforeChoice = folders.localFile(0);
    require(!folders.setDownloadDirectory("/mnt/ext1/system") &&
            !folders.setDownloadDirectory("/mnt/ext1/applications") &&
            !folders.setDownloadDirectory("/mnt/ext1/books/../system") &&
            !folders.setDownloadDirectory("relative") &&
            !folders.setDownloadDirectory(first+"/absent"), "reject system, traversal, relative and absent destinations");
    require(QFile::link(first, destination+"/link"), "create symlink destination");
    require(!folders.setDownloadDirectory(destination+"/link"), "reject symlink destination");
    require(folders.directories(destination).size() == 2 && folders.directories("/mnt/ext1/system").isEmpty(),
            "folder browser lists real children and hides links and service directories");
    require(!folders.setDownloadDirectory(QFileInfo(beforeChoice).absolutePath()), "reject account metadata directory");
    require(folders.setDownloadDirectory(first) && folders.localFile(0) == beforeChoice, "folder selection preserves old download path");
    require(folders.diagnosticLogging() && !contents(folders.diagnosticLogPath()).contains("demo"),
            "folder settings preserve logging and diagnostic log omits credentials");
    require(wait(folders, [&] { folders.download(1); }) && QFileInfo(folders.localFile(1)).absolutePath() == first, "new download uses chosen folder");
    const QString inFirst = folders.localFile(1);
    const QString foreign = first+"/102-"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".epub";
    write(foreign, "another account's book");
    require(folders.setDownloadDirectory(second), "change destination again");
    require(wait(folders, [&] { folders.download(1); }) && folders.localFile(1) == inFirst, "identical book keeps identity in previous folder");
    write(fault, "changed");
    require(wait(folders, [&] { folders.download(0); }) && QFileInfo(folders.localFile(0)).absolutePath() == second, "changed EPUB uses new destination");
    write(fault, "");
    Client savedFolders(endpoint, folderRoot); require(waitForLibrary(savedFolders),"registry snapshot loaded");
    savedFolders.showDownloaded(true);
    require(savedFolders.downloadDirectory() == second && savedFolders.books().size() == 2 &&
            !savedFolders.localFile(0).isEmpty() && !savedFolders.localFile(1).isEmpty(), "restart restores destination and books in different folders");
    require(QFile::exists(foreign), "shared download directory never swept for orphan names");
    require(QDir().rename(second, second+"-away"), "simulate missing destination");
    Client missingFolder(endpoint, folderRoot); require(waitForLibrary(missingFolder),"registry snapshot loaded");
    missingFolder.showDownloaded(true);
    require(missingFolder.downloadDirectory() == second && missingFolder.books().size() == 2, "missing directory preserves settings and repair entries");
    require(!wait(folders, [&] { folders.download(1); }) && folders.status().contains("недоступна"), "unavailable destination blocks download without fallback");
    require(QDir().rename(second+"-away", second), "restore destination");
    const QString preferences = folderRoot+"/preferences.json";
    require(QFile::rename(preferences, preferences+".saved") && QDir().mkdir(preferences), "inject folder settings save failure");
    require(!folders.setDownloadDirectory(first) && folders.downloadDirectory() == second, "failed folder save preserves current setting");
    require(!folders.setDiagnosticLogging(true) && folders.diagnosticLogging() &&
            contents(folders.diagnosticLogPath()).contains("folder save failed"),
            "diagnostic logging remains usable when preferences cannot be saved");
    require(QDir().rmdir(preferences) && QFile::rename(preferences+".saved", preferences), "restore folder settings");
    {
        Client restarted(endpoint, folderRoot);
        require(waitForLibrary(restarted) && restarted.downloadDirectory() == second,
                "restart after a failed folder change keeps the last saved destination");
    }
    const QString accountsFile = folderRoot+"/accounts.json";
    require(QFile::rename(accountsFile, accountsFile+".saved") && QDir().mkdir(accountsFile), "inject account settings save failure");
    require(!folders.configure("https://books.example.test", "other") && folders.status().contains("код") &&
            folders.username() == "demo", "failed account save reports file error and preserves connection");
    require(QDir().rmdir(accountsFile) && QFile::rename(accountsFile+".saved", accountsFile), "restore account settings");
    require((savedFolders.configure("https://books.example.test", "other") && waitForLibrary(savedFolders)) && savedFolders.books().isEmpty(), "shared folder does not expose another account's books");

    const QByteArray recoveryEpub = contents(changedFile);
    const QByteArray recoveryPdf = checkPdfReplacement(endpoint, root, fault);
    for (const auto &format : {QString("epub"), QString("pdf")}) {
        for (bool shared : {false, true}) for (bool replacement : {false, true}) for (int phase = 0; phase < 3; ++phase) {
            const QString caseName = "bookorbit-check-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
            const QString caseRoot = root+"/"+caseName;
            {
                Client setup(endpoint, caseRoot, nullptr, false); require(waitForLibrary(setup),"registry snapshot loaded");
                require((setup.configure(endpoint.toString(), "demo") && waitForLibrary(setup)), "prepare isolated transfer recovery account");
            }
            const QString caseScope = caseRoot+"/"+accountKey;
            const QString directory = shared ? "/mnt/ext1/books/"+caseName : caseScope;
            require(QDir().mkpath(directory) && QDir().mkpath(caseScope+"/transfers"), "prepare recovery paths");
            const QString nextStem = "700-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
            const QString previousStem = "700-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
            const QString nextPath = directory+"/"+nextStem+"."+format, previousPath = directory+"/"+previousStem+"."+format;
            const QString part = caseScope+"/"+nextStem+".part", journal = caseScope+"/transfers/"+nextStem+".json";
            const QByteArray nextBytes = format == "epub" ? recoveryEpub : recoveryPdf;
            const QByteArray previousBytes = format=="epub" ? contents(root+"/compressed.epub") :
                QByteArray(recoveryPdf).replace("PDF test", "PDF prev");
            auto recordFor = [&](const QString &stem, const QByteArray &bytes) {
                QJsonObject file{{"id",700},{"format",format},{"role","primary"},{"sizeBytes",double(bytes.size())}};
                QJsonObject book{{"id",700},{"title","Recovery"},{"selectedFile",file},{"files",QJsonArray{file}}};
                QJsonObject record{{"bookId",700},{"fileId",700},{"filename",stem+"."+format},{"format",format},
                    {"sha256",QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())},
                    {"bytes",double(bytes.size())},{"book",book}};
                if (shared) record["directory"]=directory;
                return record;
            };
            const auto next = recordFor(nextStem,nextBytes);
            const auto previous = replacement ? recordFor(previousStem,previousBytes) : QJsonObject{};
            if (replacement) write(previousPath,previousBytes);
            if (phase == 0) write(part,nextBytes); else write(nextPath,nextBytes);
            const QString recordPath = caseScope+"/records/700.json";
            if (phase == 2 || replacement) write(recordPath,QJsonDocument(phase == 2 ? next : previous).toJson());
            write(journal,QJsonDocument(QJsonObject{{"fileId",700},{"previous",previous},{"next",next}}).toJson());
            // Confirmed replacement keeps both versions while the reader state is uncertain.
            if (phase == 2 && replacement) {
                const auto savedJournal = contents(journal);
                write(journal,"{");
                Client malformedJournal(endpoint,caseRoot); require(waitForLibrary(malformedJournal),"registry snapshot loaded");
                require(QFile::exists(previousPath) && QFile::exists(nextPath), "malformed transfer journal blocks private fallback cleanup");
                write(journal,savedJournal);
                const QString transfers = caseScope+"/transfers";
                require(QDir().rename(transfers,transfers+".saved"), "save journal directory before substitution");
                write(transfers,"not a directory");
                Client blockedJournals(endpoint,caseRoot); require(waitForLibrary(blockedJournals),"registry snapshot loaded");
                require(QFile::exists(previousPath) && QFile::exists(nextPath), "unreadable journal directory blocks private fallback cleanup");
                require(QFile::remove(transfers) && QDir().rename(transfers+".saved",transfers), "restore journal directory");
                for (auto state : {ReaderFileState::Open,ReaderFileState::Unknown}) {
                    fakeReader=state;
                    Client deferred(endpoint,caseRoot); require(waitForLibrary(deferred),"registry snapshot loaded");
                    require(waitForMaintenance(deferred),"deferred recovery validates the current file");
                    require(QFile::exists(previousPath) && QFile::exists(nextPath) && QFile::exists(journal),
                            "open or unknown reader retains transfer journal and both versions");
                }
                fakeReader=ReaderFileState::Closed;
                write(nextPath,nextBytes+"damaged");
                Client damaged(endpoint,caseRoot); require(waitForLibrary(damaged),"registry snapshot loaded");
                require(waitForMaintenance(damaged),"damaged recovery validation settles before restoring its fixture");
                require(QFile::exists(previousPath) && QFile::exists(journal), "unconfirmed current file preserves previous version");
                write(nextPath,nextBytes);
                const QString foreignPath=directory+"/foreign."+format;
                write(foreignPath,previousBytes);
                require(QFile::remove(previousPath) && QFile::link(foreignPath,previousPath), "inject symlink instead of retired version");
                Client linked(endpoint,caseRoot); require(waitForLibrary(linked),"registry snapshot loaded");
                require(waitForMaintenance(linked),"symlink recovery validation completes");
                require(QFileInfo(previousPath).isSymLink() && QFile::exists(journal) && contents(foreignPath)==previousBytes,
                        "recovery preserves symlinks and their unrelated targets");
                require(QFile::remove(previousPath), "remove test symlink");
            }
            std::printf("RECOVERY: format=%s shared=%d replacement=%d phase=%d\n",qPrintable(format),shared,replacement,phase);
            Client recovered(endpoint,caseRoot); require(waitForLibrary(recovered),"registry snapshot loaded");
            require(waitUntil([&] {
                return !QFile::exists(journal) && !QFile::exists(part) && ClientWorkerCheck::maintenanceIdle(recovered);
            }), "restart resolves durable transfer journal and staging file");
            require(phase == 2 ? QFile::exists(nextPath) && !QFile::exists(previousPath) && contents(nextPath)==nextBytes :
                    !QFile::exists(nextPath) && (!replacement || (QFile::exists(previousPath) && contents(previousPath)==previousBytes)),
                    "recovery follows committed record for initial and replacement downloads in every format and directory");
            Client repeated(endpoint,caseRoot); require(waitForLibrary(repeated),"registry snapshot loaded");
            require(repeated.books().size() == ((phase == 2 || replacement) ? 1 : 0), "recovery is idempotent and preserves registered books");
        }
    }
    const QString guardedRoot=root+"/guarded-cleanup";
    Client guarded(endpoint,guardedRoot,nullptr,false); require(waitForLibrary(guarded),"registry snapshot loaded");
    require((guarded.configure(endpoint.toString(),"demo") && waitForLibrary(guarded)), "prepare cleanup guard account");
    const QString guardedScope=guardedRoot+"/"+accountKey;
    write(guardedScope+"/records/999.json","{");
    const QString guardedOrphan=guardedScope+"/999-"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".pdf";
    write(guardedOrphan,"%PDF-retain");
    require(wait(guarded,[&] { guarded.login(guarded.server(),"demo","demo"); }) &&
            wait(guarded,[&] { guarded.download(0); }) && QFile::exists(guardedOrphan),
            "invalid registry blocks cleanup after successful downloads as well as startup");

    const auto guardedJournals=QDir(guardedScope+"/transfers").entryList({"*.json"},QDir::Files);
    require(guardedJournals.size()==1, "deferred transfer keeps a durable journal");
    const auto journalBytes=contents(guardedScope+"/transfers/"+guardedJournals.first());
    const auto guardedJournal=QJsonDocument::fromJson(journalBytes).object();
    require(journalBytes.size()<2048 && !guardedJournal["next"].toObject().contains("book") &&
            guardedJournal["next"].toObject()["fileId"]==101, "transfer journal stores bounded file identity without duplicate book metadata");
    // New screens use the same downloader and durable records, with an isolated library.
    const QString featureRoot = root+"/features";
    Client features(endpoint, featureRoot, nullptr, false); require(waitForLibrary(features),"registry snapshot loaded");
    write(fault, "features");
    require(wait(features, [&] { features.login(features.server(), "demo", "demo"); }) && features.total() == 23, "multi-format paginated catalog");
    require(features.books()[0].toMap()["readStatus"].toMap()["status"] == "reading" &&
            features.books()[0].toMap()["readingProgress"].toDouble() == 37.5, "catalog exposes server reading status and percentage");
    require(!features.books()[3].toMap()["readingProgress"].isNull() &&
            features.books()[3].toMap()["readingProgress"].toDouble() == 0, "zero reading progress is retained");
    for (const int i : {2, 4, 5, 6})
        require(features.books()[i].toMap()["readingProgress"].isNull(), "missing or invalid percentage is not shown as zero");
    require(wait(features, [&] { features.showDetail(1); }), "load book details by stable book ID");
    require(features.detail()["readingProgress"].toDouble() == 37.5, "detail without percentage preserves catalog reading progress");
    require(features.detail()["author"].toString() == "Локальный стенд" &&
            features.detail()["description"].toString().contains("Второй абзац") &&
            !features.detail()["description"].toString().contains("<p>"), "detail author objects and HTML become readable text");
    require(features.detail()["files"].toList().size() == 5, "variants include duplicate formats but exclude sidecars");
    features.selectFile(900);
    require(features.detail()["fileId"].toInt() == 101, "cannot select a sidecar or an unknown file ID");
    features.selectFile(201);
    require(wait(features, [&] { features.downloadSelected(); }), "download chosen PDF");
    const QString pdfPath = features.localFile(0);
    require(pdfPath.endsWith(".pdf") && contents(pdfPath).startsWith("%PDF-"), "PDF retains real extension and contents");
    features.selectFile(202);
    require(wait(features, [&] { features.downloadSelected(); }), "download second format without replacing PDF");
    const QString fb2Path = features.localFile(0);
    require(fb2Path.endsWith(".fb2") && contents(fb2Path).contains("FictionBook") && QFile::exists(pdfPath), "FB2 and PDF coexist");
    require(features.detail()["canSync"].toBool(), "downloaded FB2 exposes sync action");
    const auto previousPosition=fakePosition;
    fakePosition="pbr:/word?page=0&offs=20";
    const int epubPuts=progressWrites(root,101);
    const auto originalFb2=contents(fb2Path);
    bool resetDone=false;
    ClientWorkerCheck::executor(features).submit(&features,[](const FileCancellation &) { resetProgressWork(); return true; },
        [&](bool,bool) { resetDone=true; });
    require(waitUntil([&] { return resetDone; }),"reset worker FB2 parse counter");
    require(wait(features,[&] { features.syncFile(202); }), "FB2 uploads its native position as CFI");
    bool measured=false; ProgressWork fbWork;
    ClientWorkerCheck::executor(features).submit(&features,[](const FileCancellation &) { return progressWork(); },
        [&](const ProgressWork &work,bool) { fbWork=work; measured=true; });
    require(waitUntil([&] { return measured; }) && fbWork.fb2Parses==1,"one FB2 parse covers the entire real Client upload operation");
    require(progressWrites(root,202)==1 &&
            progressWrites(root,101)==epubPuts, "FB2 progress uses its own file identity");
    require(wait(features,[&] { features.syncFile(202); }) &&
            progressWrites(root,202)==1, "unchanged FB2 does not echo upload");
    {
        const auto &registry = ClientWorkerCheck::registry(features);
        const auto baseline = registry.progressState("202", fakeProfile);
        const auto before = fakePosition, applied = appliedCfi;
        write(fault, "fb2_boundary");
        require(!baseline.isEmpty() && !wait(features, [&] { features.syncFile(202); }) &&
                features.status() == uiMessage("could_not_match_the_server_cfi_to_this_book_progress_was_kept_unchanged").text() &&
                registry.progressState("202", fakeProfile) == baseline && fakePosition == before &&
                appliedCfi == applied && progressWrites(root, 202) == 1,
                "ambiguous FB2 gap leaves both positions and the confirmed baseline intact");
    }
    fakePosition="pbr:/word?page=0&offs=21";
    const int bookGets = requests(root,"GET /api/v1/reading-progress?bookId=1");
    write(fault,"fb2_remote");
    require(!wait(features,[&] { features.syncFile(202); }) && features.progressConflict(), "FB2 changes on both sides require explicit choice");
    fakeReader=ReaderFileState::Open;
    require(!wait(features,[&] { features.resolveProgress(false); }) && fakePosition.endsWith("offs=21"), "open FB2 is never overwritten");
    fakeReader=ReaderFileState::Closed;
    require(wait(features,[&] { features.resolveProgress(false); }) && fakePosition=="pbr:/word?page=0&offs=0", "server FB2 position maps back to native coordinates");
    require(wait(features,[&] { features.syncFile(202); }) &&
            progressWrites(root,202)==1, "applied FB2 position is acknowledged without echo");
    require(features.detail().value("readingProgress",-1).toDouble()==63 &&
            requests(root,"GET /api/v1/reading-progress?bookId=1") > bookGets,
            "syncing another format retains the server percentage of the primary file");
    const auto formatScope=QFileInfo(fb2Path).absolutePath();
    for (const auto *key:{"201","202"})
        require(QJsonDocument::fromJson(contents(formatScope+"/records/"+key+".json")).object()["book"].toObject()["readingProgress"].toDouble(-1)==63,
                "reading state is saved consistently across downloaded formats of the same book");
    require(contents(fb2Path)==originalFb2, "FB2 sync preserves the original file bytes");
    fakePosition=previousPosition;
    write(fault,"features");
    features.selectFile(101);
    require(wait(features, [&] { features.downloadSelected(); }), "EPUB remains available beside other formats");
    const QString epubPath = features.localFile(0);
    features.selectFile(203);
    require(wait(features, [&] { features.downloadSelected(); }) && features.localFile(0) != epubPath && QFile::exists(epubPath),
            "two EPUB files of one book keep distinct file identities");
    require(features.syncSummary()["total"].toInt()==1 && features.syncBooks()[0].toMap()["files"].toList().size()==3 &&
            features.syncSummary()["unsupported"].toInt()==0, "two EPUBs and FB2 have three sync actions under one book; PDF stays readable");
    const QString categoriesRoot=root+"/category-check", categoriesScope=categoriesRoot+"/"+QFileInfo(scope).fileName();
    require(QDir().mkpath(categoriesScope+"/records"),"create isolated sync category fixture");
    write(categoriesRoot+"/accounts.json",contents(featureRoot+"/accounts.json"));
    auto categoryRecord=QJsonDocument::fromJson(contents(featureRoot+"/"+QFileInfo(scope).fileName()+"/records/101.json")).object();
    categoryRecord.remove("directory");
    categoryRecord.remove("progress");
    require(QFile::copy(epubPath,categoriesScope+"/"+categoryRecord["filename"].toString()),"copy category fixture EPUB into its own scope");
    for (const auto &state:QStringList{"unknown","network","conflict","reader","reader_unknown","pending","uncertain","auth","file","position","error","synced"}) {
        categoryRecord["syncStatus"]=QJsonObject{{"state",state},{"profile",fakeProfile}};
        write(categoriesScope+"/records/101.json",QJsonDocument(categoryRecord).toJson());
        Client category(endpoint,categoriesRoot); require(waitForLibrary(category),"registry snapshot loaded");
        const QString group=state=="synced" ? "synced" : (state=="unknown" || state=="network") ? "waiting" : "attention";
        require(!category.syncBooks().isEmpty() && category.syncBooks()[0].toMap()["group"]==group && category.syncSummary()["waiting"].toInt()+category.syncSummary()["attention"].toInt()+category.syncSummary()["synced"].toInt()==1,
            "every persisted sync state maps to one book category");
    }
    fakeRecents={{epubPath,{10,100}},{features.localFile(0),{10,100}},{pdfPath,{11,90}}};
    features.refreshRecents(); require(waitForRecents(features),"history refresh completes");
    require(features.historyAvailable() && features.recentBook()["fileId"].toInt()==203,
        "native aliases with equal opentime prefer the user's selected variant");
    features.selectFile(101); features.refreshRecents(); require(waitForRecents(features),"history refresh completes");
    require(features.recentBook()["fileId"].toInt()==101, "equal native times honor a changed preferred file");
    features.selectFile(201); features.refreshRecents(); require(waitForRecents(features),"history refresh completes");
    require(features.recentBook()["fileId"].toInt()==101,"equal aliases without a recent preferred format choose the smaller file ID");
    require(QFile::rename(epubPath,epubPath+".recent-test"),"temporarily remove only the isolated recent candidate");
    features.refreshRecents(); require(waitForRecents(features),"history refresh completes");
    require(features.recentBook()["fileId"].toInt()==203,"missing native recent file never receives a read action");
    require(QFile::rename(epubPath+".recent-test",epubPath),"restore isolated recent candidate");
    fakeProfile="empty-profile"; fakeRecents.clear(); features.refreshRecents();
    require(features.recentBook().isEmpty(), "profile switch clears the previous recent snapshot immediately");
    require(waitForRecents(features),"new profile history completes"); fakeProfile="default";
    historyReadable=false; features.refreshRecents(); require(waitForRecents(features),"history refresh completes");
    require(!features.historyAvailable() && features.recentBook().isEmpty(), "unavailable native history has no client-only fallback");
    historyReadable=true; fakeRecents.clear(); features.refreshRecents(); require(waitForRecents(features),"history refresh completes");
    features.selectFile(201);
    require(!wait(features, [&] { features.syncSelected(); }) && features.status().contains("EPUB и поддерживаемых FB2"), "PDF never enters position synchronization");
    opened = false;
    require(wait(features, [&] { features.openSelected(); }) && opened, "selected PDF uses the native opener boundary");
    require(features.localFile(0) == pdfPath, "successful open remembers the chosen variant");
    write(fault, "invalid_content");
    require(!wait(features, [&] { features.downloadSelected(); }) && QFile::exists(pdfPath), "invalid PDF body cannot replace downloaded file");
    features.selectFile(202);
    require(!wait(features, [&] { features.downloadSelected(); }) && QFile::exists(fb2Path), "invalid FB2 body cannot replace downloaded file");
    write(fault, "features");
    features.selectFile(205);
    require(wait(features, [&] { features.downloadSelected(); }) && !features.detail()["readable"].toBool(), "other book formats can be saved without promising native opening");
    require(!wait(features, [&] { features.openSelected(); }), "unsupported opener is explicit");
    features.showDownloaded(true);
    require(features.books().size() == 1, "downloaded variants share one book row");
    Client featureRestart(endpoint, featureRoot); require(waitForLibrary(featureRestart),"registry snapshot loaded");
    require(featureRestart.books().size() == 1 && featureRestart.books()[0].toMap()["fileCount"].toInt() == 5,
            "all format records survive restart");
    featureRestart.showDetail(1);
    require(featureRestart.detail()["description"].toString().contains("Аннотация") && !featureRestart.authenticated(),
            "downloaded detail metadata remains readable offline");
    featureRestart.selectFile(201);
    networkAvailable = false;
    opened = false;
    require(wait(featureRestart, [&] { featureRestart.openSelected(); }) && opened, "cached file opens without metadata network access");
    networkAvailable = true;
    write(fault,"features");
    const QString featureScope=featureRoot+"/"+QFileInfo(scope).fileName();
    const auto pdfBeforeCheck=contents(pdfPath), fb2BeforeCheck=contents(fb2Path);
    require(wait(features,[&] { features.verifyLibrary(); }) && features.status().contains("Файлов: 5; совпало: 5"),
            "verification counts all five format files of one book, not one book row");
    require(contents(pdfPath)==pdfBeforeCheck && contents(fb2Path)==fb2BeforeCheck &&
            QFile::exists(featureScope+"/records/205.json"), "full check keeps all downloaded variants unchanged");
    auto cancelBetween=QObject::connect(&features,&Client::feedbackChanged,&features,[&] {
        if (features.verifyingLibrary() && features.status().contains("Локальный файл совпадает"))
            features.cancelLibraryVerification();
    });
    require(!wait(features,[&] { features.verifyLibrary(); }) && features.status().contains("совпало: 1") &&
            features.status().contains("не проверено: 4"), "cancellation between files preserves completed result and skips remaining files");
    QObject::disconnect(cancelBetween);
    write(fault, "error");
    require(!wait(features, [&] { features.selectTab(2); }) && features.canRetry() && features.collections().isEmpty(),
            "first failed collections request offers retry");
    features.selectTab(0);
    write(fault, "features");
    features.selectTab(2);
    require(waitUntil([&] { return !features.busy(); }) && features.collections().size() == 3,
            "reopening Collections retries a failed first load and excludes legacy podcast collections");
    write(fault, "collections_without_media_type");
    require(wait(features, [&] { features.selectTab(2); }) && features.collections().size() == 3 &&
            features.collections().at(1).toMap().value("id").toInt() == 12,
            "collections from BookOrbit 3.7 and later load without mediaType");
    write(fault, "error");
    require(!wait(features, [&] { features.openCollection(12, "Общая библиотека"); }) && features.canRetry() && features.books().isEmpty(),
            "first failed collection books request offers retry");
    features.selectTab(0);
    write(fault, "features");
    features.selectTab(2);
    require(waitUntil([&] { return !features.busy(); }) && features.collectionId() == 12 && features.total() == 23 && features.books().size() == 10,
            "reopening the collection retries the first page and uses paginated server membership");
    require(wait(features, [&] { features.refresh(2); }) && features.books().size() == 3 && features.collectionId() == 12,
            "last page stays in selected collection");
    require(wait(features, [&] { features.refresh(0, "Автор коллекции"); }) && features.total() == 20,
            "Cyrillic collection search is URL encoded and scoped");
    write(fault, "error");
    require(!wait(features, [&] { features.refresh(0, "Автор коллекции"); }) && features.books().size()==10 && features.catalogQuery()=="Автор коллекции",
            "collection failure preserves the validated page and committed query");
    write(fault, "features");
    require(wait(features, [&] { features.retry(); }) && features.collectionId() == 12 && features.total() == 20,
            "retry preserves collection and search");
    require(wait(features, [&] { features.openCollection(13, "Пустая коллекция"); }) && features.books().isEmpty(), "empty collection is a successful empty response");
    require(!wait(features, [&] { features.openCollection(99, "Удалённая коллекция"); }) && features.books().isEmpty(), "deleted collection does not fall back to global catalog");
    write(fault, "renew");
    require(wait(features, [&] { features.showCollections(); }) && features.authenticated(), "collection 401 renews session and retries array response");
    require(wait(features, [&] { features.openCollection(12, "Общая библиотека"); }), "collection before token expiry");
    write(fault, "relogin");
    require(!wait(features, [&] { features.refresh(1); }) && !features.authenticated() && !features.hasSavedSession(),
            "rejected refresh token clears saved session and requests a password");
    require(wait(features, [&] { features.login(features.server(), "demo", "demo"); }) &&
            wait(features, [&] { features.openCollection(12, "Общая библиотека"); }) &&
            wait(features, [&] { features.refresh(1); }) &&
            features.collectionId() == 12 && features.page() == 1 && features.total() == 23,
            "explicit login restores access to collection page");
    write(fault, "encoded_search");
    for (const QString &query : {QString("C++"),QString("+"),QString(" "),QString("пробел"),QString("%"),
                               QString("%2B"),QString("&"),QString("?"),QString("#"),QString("=")}) {
        require(wait(features, [&] { features.refresh(0, query); }) && features.total() == 23 &&
                features.books().first().toMap()["title"].toString() == query,
                "collection search round-trips literal reserved characters and Cyrillic");
    }
    require(wait(features, [&] { features.refresh(2, "C++"); }) && features.books().size() == 3 &&
            features.books().first().toMap()["title"].toString() == "C++",
            "encoded search survives pagination");
    write(fault, "error");
    require(!wait(features, [&] { features.refresh(0, "%2B"); }) && features.hasSavedSession(),
            "server failure retains saved session and encoded query");
    write(fault, "encoded_search");
    require(wait(features, [&] { features.retry(); }) && features.total() == 23 &&
            features.books().first().toMap()["title"].toString() == "%2B",
            "retry preserves literal percent encoding in collection search");
    write(fault, "bad_collections");
    const auto cachedCollections = features.collections();
    require(!wait(features, [&] { features.showCollections(); }) && features.collections() == cachedCollections,
            "wrong collection response preserves the previously loaded list");
    write(fault, "features");
    require(wait(features, [&] { features.retry(); }), "retry collection list after malformed response");
    require(wait(features, [&] { features.openCollection(11, "К прочтению"); }) && features.total() == 2, "own collection membership");
    require(wait(features, [&] { features.showDetail(1); features.closeDetail(); }) && !features.detailVisible() && features.collectionId() == 11,
            "late detail response cannot reopen a closed card or leave collection");
    require(wait(features, [&] { features.showDetail(1); }), "reopen details in collection");
    require(wait(features, [&] { features.openCollection(12, "Общая библиотека", 120, 250); }), "follow collection link from book details");
    const auto restoredView = features.backFromCollection();
    require(features.detailVisible() && features.detail()["bookId"].toInt() == 1 && features.collectionId() == 11 &&
            restoredView["catalogY"].toDouble() == 120 && restoredView["detailY"].toDouble() == 250,
            "back from linked collection restores the previous book and navigation context");
    const int rssBefore=rssKiB();
    for (int step=0; step<100; ++step) {
        require(wait(features,[&] { features.showDetail(1); }), "navigation detail loads");
        require(wait(features,[&] { features.openCollection(step%2 ? 11 : 12, "Коллекция"); }), "navigation collection loads");
    }
    bool bounded=true;
    for (int step=0; step<16; ++step) bounded &= !features.backFromCollection().isEmpty();
    bounded &= features.backFromCollection().isEmpty();
    require(bounded, "100 collection transitions retain at most 16 history entries");
    const int rssAfter=rssKiB();
    std::printf("RSS navigation KiB: before=%d after=%d delta=%d\n",rssBefore,rssAfter,rssAfter-rssBefore);
    write(fault, "error");
    require(!wait(features, [&] { features.refreshDetail(); }) && features.detail()["description"].toString().contains("Аннотация"),
            "failed detail refresh preserves known metadata and downloaded actions");
    write(fault, "");
    require(features.configure("https://books.example.test", "other") && waitForLibrary(features) &&
            features.offlineOnly() && !features.detailVisible() && features.collections().isEmpty() && features.books().isEmpty(),
            "account change returns to Downloads and clears details, collections and file selection context");
    const QString coverRoot=root+"/cover-limit-check";
    const QString coverKey=QString::fromLatin1(QCryptographicHash::hash((endpoint.toString()+"\n").toUtf8(),QCryptographicHash::Sha256).toHex().left(24));
    const QString coverScope=coverRoot+"/"+coverKey;
    require(QDir().mkpath(coverScope), "create isolated cover cache");
    QJsonObject manyVersions;
    for (int id=1000; id<1070; ++id) {
        write(coverScope+"/cover-"+QString::number(id)+".png", "transient");
        manyVersions[QString::number(id)]="v1";
    }
    write(coverScope+"/cover-index.json",QJsonDocument(manyVersions).toJson());
    Client boundedCache(endpoint,coverRoot,nullptr,false); require(waitForLibrary(boundedCache),"registry snapshot loaded");
    require(waitUntil([&] { return QDir(coverScope).entryList({"cover-*.png"},QDir::Files).size()==64; }),
            "restart bounds transient cover cache to 64 files after deferred maintenance");
    // First-download restoration waits for native registration and never uploads.
    for (int scenario=0;scenario<6;++scenario) {
        Client restore(endpoint,root+"/restore-"+QString::number(scenario)); require(waitForLibrary(restore),"registry snapshot loaded");
        write(fault,"features");
        require(wait(restore,[&] { restore.login(restore.server(),"demo","demo"); }),"restore fixture signs in");
        require(wait(restore,[&] { restore.showDetail(1); }),"restore fixture selects FB2");
        restore.selectFile(202);
        const QString initial=scenario==0 ? "pbr:/page?page=0" : scenario==4 ? "pbr:/word?page=0&offs=0" : scenario==5 ? "pbr:/page?page=1" : "";
        fakePosition=initial; appliedCfi.clear(); indexed=false;
        fakeReader=scenario==2 ? ReaderFileState::Open : ReaderFileState::Closed;
        const int before=progressWrites(root,202);
        write(fault,"fb2_restore");
        afterScan=[&] {
            if (scenario!=1) QTimer::singleShot(500,&restore,[] { indexed=true; });
            if (scenario==3) QTimer::singleShot(100,&restore,[] { fakeProfile="changed-before-registration"; });
        };
        require(wait(restore,[&] { restore.downloadSelected(); }),"download remains successful even when restoration needs attention");
        afterScan={};
        require(!restore.localFile(0).isEmpty() && progressWrites(root,202)==before,
                "automatic restore retains original FB2 and never uploads progress");
        if (scenario==0) {
            require(appliedCfi=="epubcfi(/6/2!/4/2/4/1:4)" && fakePosition=="pbr:/word?page=0&offs=21",
                    "first FB2 download automatically restores server position after delayed indexing");
            require(restore.syncBooks().first().toMap()["state"]=="synced","automatic restore persists synchronization result");
        } else {
            require(appliedCfi.isEmpty() && fakePosition==initial,"timeout, open reader, changed profile or existing position prevents restoration");
            require(!restore.status().isEmpty(),"retained download reports why restoration did not finish");
        }
        fakeReader=ReaderFileState::Closed; fakeProfile="default"; indexed=true;
    }
    // Characterization of syncBook branches: other server coordinates, batch conflicts, CFI-less progress, changed confirmation.
    {
        Client chars(endpoint,root+"/char-sync"); require(waitForLibrary(chars),"registry snapshot loaded");
        const auto cfiAt=[](int n) { return QString("pbr:/webkit?##epubcfi(/6/2!/4/%1/1)").arg(n); };
        const auto writesForFile=[&](int id) { return progressWrites(root,id); };
        fakeReader=ReaderFileState::Closed; fakeProfile="default"; indexed=true; applyAllowed=true; blockedPath.clear();
        fakePosition=cfiAt(62); write(fault,"progress_at_62");
        require(wait(chars,[&] { chars.login(chars.server(),"demo","demo"); }) && wait(chars,[&] { chars.showDownloaded(false); }) &&
                wait(chars,[&] { chars.download(0); }) && wait(chars,[&] { chars.download(1); }), "characterization fixture downloads two books");
        const QString charScope=QFileInfo(chars.localFile(0)).absolutePath();
        const auto progressOf=[&](int id) { return QJsonDocument::fromJson(contents(charScope+"/records/"+QString::number(id)+".json")).object()["progress"].toObject(); };
        const auto stateOf=[&](int id) { for (const auto &row:chars.syncBooks()) for (const auto &file:row.toMap()["files"].toList()) if (file.toMap()["fileId"].toInt()==id) return file.toMap()["state"].toString(); return QString{}; };
        const auto agree=[&] { // equal local and server positions replace the whole progress journal with a fresh baseline
            fakePosition=cfiAt(62); write(fault,"progress_at_62");
            require(wait(chars,[&] { chars.syncFile(101); }) && wait(chars,[&] { chars.syncFile(102); }) &&
                    progressOf(101)["localBase"]==nativeCfi(cfiAt(62)) && !progressOf(101).contains("conflictRemote") && !progressOf(101).contains("outgoing"),
                    "equal positions acknowledge a clean baseline");
        };
        agree();
        const auto agreedProgress=progressOf(101);
        const int completedPuts=writesForFile(101), completedGets=requests(root,"GET /api/v1/reading-progress?fileId=101");
        const auto completedApplied=appliedCfi;
        write(fault,"completed_without_cfi"); fakePosition=cfiAt(14); fakeCompleted=true;
        require(wait(chars,[&] { chars.syncFile(101); }) && stateOf(101)=="synced" &&
                chars.status()==uiMessage("book_is_marked_as_read_on_both").text() &&
                chars.books().first().toMap()["readStatus"].toMap()["status"]=="read" &&
                progressOf(101)==agreedProgress && writesForFile(101)==completedPuts && appliedCfi==completedApplied && fakePosition==cfiAt(14),
                "matching read statuses succeed without a server CFI or changes to the positions or baseline");
        write(fault,"completed_without_progress"); fakePosition="pbr:/page?page=0";
        require(wait(chars,[&] { chars.syncFile(101); }) && stateOf(101)=="synced" &&
                requests(root,"GET /api/v1/reading-progress?fileId=101")==completedGets && writesForFile(101)==completedPuts &&
                appliedCfi==completedApplied && fakePosition=="pbr:/page?page=0",
                "matching read statuses succeed when BookOrbit has no progress and PocketBook has a placeholder position");
        write(fault,"completed_without_cfi"); fakePosition=cfiAt(14); fakeCompleted=false;
        require(!wait(chars,[&] { chars.syncFile(101); }) && stateOf(101)=="position" && writesForFile(101)==completedPuts,
                "a book marked read only in BookOrbit still requires an exact position");
        // Exact CFI is absent but the percentage is not zero: no automatic direction is safe.
        write(fault,"progress_without_cfi"); fakeCompleted=true;
        auto beforeNoCfi=progressOf(101); QString appliedBefore=appliedCfi; int putsBefore=writesForFile(101);
        require(!wait(chars,[&] { chars.syncFile(101); }) && chars.status()==uiMessage("the_server_has_progress_without_an_exact_cfi_automatic_sync_is_n_df1162").text() &&
                writesForFile(101)==putsBefore && appliedCfi==appliedBefore && fakePosition==cfiAt(14) && !chars.progressConflict() && progressOf(101)==beforeNoCfi,
                "reader-only completion does not bypass the protection for server progress without a CFI");
        fakeCompleted=false;
        // Local changed, server unchanged since baseline, but the server record holds positionSeconds: upload must stop.
        write(fault,"progress_at_62_seconds"); fakePosition=cfiAt(10);
        beforeNoCfi=progressOf(101); putsBefore=writesForFile(101);
        require(!wait(chars,[&] { chars.syncFile(101); }) && chars.status()==uiMessage("the_server_record_contains_other_reading_coordinates_upload_stop_23d8ab").text() &&
                writesForFile(101)==putsBefore && !chars.progressConflict() && progressOf(101)==beforeNoCfi,
                "other server coordinates stop an automatic upload without PUT or journal change");
        // Both sides changed: the dialog forbids choosing local and an explicit local choice is refused too.
        write(fault,"progress_at_82_seconds");
        require(!wait(chars,[&] { chars.syncFile(101); }) && chars.progressConflict() && chars.conflictPositions().size()==2 && writesForFile(101)==putsBefore,
                "other server coordinates plus two changed sides open the conflict dialog");
        for (const auto &entry:chars.conflictPositions()) {
            const auto choice=entry.toMap();
            if (choice["local"].toBool())
                require(!choice["canUse"].toBool() && choice["notice"].toString()==QCoreApplication::translate("BookOrbit","Upload stopped to preserve other server position data."),
                        "local choice is unusable and explains that other server data would be lost");
            else require(choice["canUse"].toBool() && choice["notice"].toString().isEmpty(), "server choice stays usable");
        }
        require(!wait(chars,[&] { chars.resolveProgress(true); }) && chars.status()==uiMessage("the_server_record_contains_other_reading_coordinates_upload_stop_23d8ab").text() &&
                writesForFile(101)==putsBefore, "explicit local choice cannot erase other server coordinates");
        chars.dismissConflict();
        // After a PUT the confirming GET reports another CFI: the baseline must not advance to the uploaded one.
        agree();
        fakePosition=cfiAt(10); write(fault,"confirm_changed"); putsBefore=writesForFile(101);
        require(!wait(chars,[&] { chars.syncFile(101); }) && chars.status()==uiMessage("the_server_position_changed_after_upload_check_again").text() &&
                writesForFile(101)==putsBefore+1 && progressOf(101)["localBase"]==nativeCfi(cfiAt(62)) && progressOf(101)["outgoing"].toObject()["cfi"]==nativeCfi(cfiAt(10)) &&
                stateOf(101)=="uncertain", "changed confirmation keeps the old baseline and the journaled upload");
        // Batch: a conflict is stored for both books without any PUT and without opening the dialog.
        agree();
        write(fault,"progress_at_82"); fakePosition=cfiAt(10); putsBefore=writesForFile(101); const int otherPuts=writesForFile(102);
        wait(chars,[&] { chars.syncAll(); });
        require(!chars.progressConflict() && writesForFile(101)==putsBefore && writesForFile(102)==otherPuts, "batch conflict sends nothing and shows no blocking dialog");
        for (const int id:{101,102}) {
            const auto progress=progressOf(id);
            require(progress["conflictLocal"]==nativeCfi(cfiAt(10)) && progress["conflictRemote"].toObject()["cfi"].toString()==QString("epubcfi(/6/2!/4/82/1)") &&
                    progress["localBase"]==nativeCfi(cfiAt(62)) && stateOf(id)=="conflict", "batch persists both conflicting positions and marks the book as conflict");
        }
        write(fault,"completed_without_cfi"); fakePosition=cfiAt(82); fakeCompleted=true;
        require(wait(chars,[&] { chars.syncAll(); }) && stateOf(101)=="synced" && stateOf(102)=="synced" &&
                progressOf(101)==agreedProgress && writesForFile(101)==putsBefore && writesForFile(102)==otherPuts,
                "batch recognizes a completed book, clears its old conflict and keeps its last confirmed positions");
        fakeCompleted=false;
        agree();
        checkStoppedBatch(chars, root, fault);
        write(fault,"");
    }
    checkCatalogPersistence(endpoint, root, fault);
    checkBookFiles(endpoint, root, fault);
    checkCatalog313(endpoint, root, fault);
    std::puts("PASS: stage 3 client checks");
}
