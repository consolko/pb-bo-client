#include "download_job.h"

#include "book_merge_job.h"
#include "device.h"
#include "download_record.h"
#include "download_registry.h"
#include "registry_storage.h"
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStorageInfo>
#include <QUuid>
#include <utility>

namespace {
bool usableDirectory(const QString &scope, const QString &path) {
    const QFileInfo dir(path);
    if (!dir.isDir() || !dir.isWritable() || dir.canonicalFilePath() != path) return false;
    const QStorageInfo a(scope), b(path);
    return a.isValid() && b.isValid() && a.isReady() && b.isReady() && !a.device().isEmpty() &&
           a.device() == b.device() && a.rootPath() == b.rootPath();
}

QJsonObject identity(const QJsonObject &record) {
    QJsonObject result;
    for (const auto key : {"fileId", "filename", "format", "sha256", "bytes", "directory"})
        if (record.contains(key)) result[key] = record[key];
    return result;
}

UiMessage staleOperation() {
    return uiMessage("the_file_profile_or_account_changed_retry_the_operation");
}

UiMessage incomplete() {
    return uiMessage("download_incomplete_try_again_the_previous_file_was_kept");
}

struct StageResult {
    bool journal = false;
    bool invalidContent = false;
    FileStamp stamp;
    QString error;
};

struct RecordResult {
    FileCommitResult write;
    FileStamp stamp;
};
}

DownloadJob::DownloadJob(BookOrbitSession &session, FileExecutor &executor, DownloadRegistry &registry, QObject *parent)
    : QObject(parent), session(session), files(executor), registry(registry) {}

DownloadJob::~DownloadJob() {
    state = Phase::Finished;
    stopPending();
}

void DownloadJob::stopPending() {
    if (activeTask) activeTask->store(true);
    activeTask.reset();
    if (reply) {
        disconnect(reply, nullptr, this, nullptr);
        if (!reply->isFinished()) reply->abort();
        reply.clear();
    }
    output.reset();
}

void DownloadJob::cancel() {
    if (!cancellable()) return;
    result.cancelled = true;
    finish(uiMessage("download_cancelled_the_previous_file_was_kept"));
}

void DownloadJob::finish(UiMessage message, bool success) {
    if (state == Phase::Finished) return;
    if (!success && (state == Phase::Staging || state == Phase::Moving || state == Phase::Committing) &&
        generation == registry.generation() && scope == registry.scope()) {
        registry.blockTransfer(journal);
    }
    state = Phase::Finished; // abort() may synchronously deliver a JSON response.
    stopPending();
    result.success = success;
    result.message = std::move(message);
    auto done = std::move(completed);
    if (done) done(std::move(result));
}

bool DownloadJob::enter(Phase phase, UiMessage message) {
    state = phase;
    // A UI observer may cancel this job or start another one synchronously.
    QPointer<DownloadJob> self(this);
    auto notify = changed;
    if (notify) notify(phase, std::move(message));
    return self && state == phase && acceptContext();
}

bool DownloadJob::validContext() const {
    return (!current || current()) && registry.generation() == generation && registry.scope() == scope &&
           session.scopeDir() == scope && readerProfile() == profile && registry.revision(id) == revision &&
           fileStamp(oldFile) == oldStamp;
}

bool DownloadJob::acceptContext() {
    if (state == Phase::Finished) return false;
    if (validContext()) return true;
    finish(staleOperation());
    return false;
}

bool DownloadJob::readerClosed() const {
    return (previous.isEmpty() && !QFile::exists(oldFile)) || readerFileState(oldFile) == ReaderFileState::Closed;
}

bool DownloadJob::checkNetwork() {
    QPointer<DownloadJob> self(this);
    const bool connected = connectNetwork();
    if (!self || state == Phase::Finished) return false;
    if (connected) return acceptContext();
    finish(uiMessage("wi_fi_is_disconnected_connect_to_a_network_and_try_again"));
    return false;
}

void DownloadJob::start(QJsonObject book, QString destination, bool renew, bool refetch, PdfBackup backup) {
    if (state != Phase::Preparing || !id.isEmpty()) return;
    result.book = std::move(book);
    directory = std::move(destination);
    pdfBackup = backup;
    allowRefresh = renew;
    generation = registry.generation();
    scope = registry.scope();
    profile = readerProfile();
    edition = Edition::fromJson(result.book.value("selectedFile").toObject());
    id = QString::number(edition.id.value);
    revision = registry.revision(id);
    previous = registry.record(id);
    result.first = previous.isEmpty();
    const int bookId = result.book.value("id").toInt();
    if (bookId <= 0 || (!result.first && previous.value("bookId").toInt() != bookId)) {
        finish(uiMessage("this_file_is_already_linked_to_another_book_refresh_the_details"));
        return;
    }
    if (!edition.id.value) {
        finish(downloadMessage(edition.downloadReason));
        return;
    }
    oldFile = result.first ? scope + "/" + id + "." + edition.format : registry.recordFile(id, previous);
    if (oldFile.isEmpty()) {
        finish(uiMessage("invalid_downloaded_book_record"));
        return;
    }
    oldStamp = fileStamp(oldFile);
    recordPath = registry.recordPath(id);
    registryStamp = fileStamp(recordPath);
    checkMetadata = !result.first || refetch;
    if (checkMetadata) fetchMetadata();
    else receive();
}

void DownloadJob::fetchMetadata() {
    if (!enter(Phase::Metadata, uiMessage("checking_the_current_file_version")) || !checkNetwork()) return;
    const auto path = "/api/v1/books/" + QString::number(result.book.value("id").toInt());
    reply = session.jsonRequest(path, {}, true, BookOrbitSession::JsonShape::Object,
        [self = QPointer<DownloadJob>(this)](const BookOrbitSession::JsonResult &response) {
            if (self && self->state == Phase::Metadata) self->acceptMetadata(response);
        });
}

void DownloadJob::acceptMetadata(const BookOrbitSession::JsonResult &response) {
    reply.clear();
    if (!acceptContext()) return;
    if (response.httpStatus == 401 && allowRefresh && session.canRefresh()) {
        refresh();
        return;
    }
    if (response.httpStatus == 404 && response.mergedBookId > 0) {
        auto *merge = new BookMergeJob(session, files, registry, this);
        merge->current = [this] { return state == Phase::Metadata && validContext(); };
        merge->completed = [this](BookMergeJob::Result moved) {
            if (state != Phase::Metadata) return;
            if (!moved.ok()) {
                result.unauthorized = moved.unauthorized;
                finish(moved.error);
                return;
            }
            result.book = std::move(moved.book);
            if (result.first) {
                edition = Edition::fromJson(result.book.value("selectedFile").toObject());
                receive();
                return;
            }
            // The verification already streamed the full server copy and
            // checked both local digests. Never replace the file on a merge.
            result.unchanged = true;
            finish(uiMessage("book_already_downloaded"), true);
        };
        merge->start(result.book.value("id").toInt(), response.mergedBookId, edition.id.value);
        return;
    }
    if (!response.ok()) {
        result.unauthorized = response.httpStatus == 401;
        finish(response.message);
        return;
    }
    const auto &metadata = response.object;
    if (metadata.value("id") != result.book.value("id") || !metadata.value("files").isArray()) {
        finish(uiMessage("could_not_get_current_file_details"));
        return;
    }
    // A repair may have a different size but may not silently switch editions.
    QJsonObject selected;
    for (const auto value : metadata.value("files").toArray()) {
        const auto candidate = value.toObject();
        const auto currentEdition = Edition::fromJson(candidate);
        if (currentEdition.id.value == edition.id.value && currentEdition.contentRole() && !currentEdition.format.isEmpty()) {
            selected = candidate;
            break;
        }
    }
    if (selected.isEmpty()) {
        finish(uiMessage("the_selected_file_is_no_longer_on_the_server_refresh_the_book_details"));
        return;
    }
    if (fileFormat(selected) != edition.format) {
        finish(uiMessage("the_server_file_format_has_changed_refresh_the_book_details"));
        return;
    }
    edition = Edition::fromJson(selected);
    result.book["selectedFile"] = selected;
    auto variants = result.book.value("files").toArray();
    for (int i = 0; i < variants.size(); ++i)
        if (variants[i].toObject().value("id").toInt() == edition.id.value) variants[i] = selected;
    result.book["files"] = variants;
    receive();
}

void DownloadJob::refresh() {
    allowRefresh = false;
    output.reset();
    if (!enter(Phase::Refreshing, uiMessage("refreshing_session")) || !checkNetwork()) return;
    // The session may also serve other callers. Cancelling this job suppresses
    // its continuation without aborting their refresh or losing a rotated token.
    session.refresh([self = QPointer<DownloadJob>(this), observer = QPointer<QObject>(parent()),
                     notify = refreshed](const BookOrbitSession::JsonResult &response) {
        if (!self || self->state != Phase::Refreshing || !self->acceptContext()) {
            if (observer && notify && (response.ok() || response.credentialsRejected)) notify(false);
            return;
        }
        if (!response.ok()) {
            self->result.unauthorized = response.credentialsRejected;
            self->finish(response.cancelled ? staleOperation() : response.message);
            return;
        }
        if (notify) notify(true);
        if (!self || self->state != Phase::Refreshing || !self->acceptContext()) return;
        if (self->checkMetadata) self->fetchMetadata();
        else self->receive();
    });
}

void DownloadJob::receive() {
    if (!edition.canDownload()) {
        finish(downloadMessage(edition.downloadReason));
        return;
    }
    if (!readerClosed()) {
        finish(uiMessage("close_the_book_in_the_built_in_reader_and_retry_the_download"));
        return;
    }
    if (!usableDirectory(scope, directory)) {
        finish(downloadMessage(DownloadReason::UnavailableDirectory));
        return;
    }
    if (!checkNetwork()) return;
    const auto stem = id + "-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    staging = scope + "/" + stem + ".part";
    finalPath = directory + "/" + stem + "." + edition.format;
    journal = scope + "/transfers/" + stem + ".json";
    output = std::make_shared<QSaveFile>(staging);
    output->setDirectWriteFallback(false);
    if (!output->open(QIODevice::WriteOnly)) {
        finish(uiMessage("could_not_create_the_book_file"));
        return;
    }
    bytes = 0;
    hash.reset();
    reply = session.get("/api/v1/books/files/" + id + "/download");
    reply->setReadBufferSize(65536);
    connect(reply, &QNetworkReply::readyRead, this, &DownloadJob::readBody);
    connect(reply, &QNetworkReply::finished, this, &DownloadJob::bodyFinished);
    enter(Phase::Receiving, uiMessage("downloading_book"));
}

void DownloadJob::readBody() {
    if (state != Phase::Receiving) return;
    while (reply->bytesAvailable() > 0) {
        const auto chunk = reply->read(65536);
        bytes += chunk.size();
        if (chunk.isEmpty() || bytes > maxBook || output->write(chunk) != chunk.size()) {
            finish(incomplete());
            return;
        }
        hash.addData(chunk);
    }
}

void DownloadJob::bodyFinished() {
    if (state != Phase::Receiving || !acceptContext()) return;
    const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto error = reply->error();
    const auto type = reply->header(QNetworkRequest::ContentTypeHeader).toString().toLower();
    if (diagnostic) diagnostic("download", {{"error", int(error)}, {"http", code}});
    if (code == 401) {
        reply.clear();
        if (allowRefresh && session.canRefresh()) refresh();
        else {
            result.unauthorized = true;
            finish(uiMessage("session_expired_sign_in_again_to_download"));
        }
        return;
    }
    if (error != QNetworkReply::NoError || code != 200 || type.startsWith("application/json") ||
        (type.startsWith("text/html") && edition.format != "html" && edition.format != "htm")) {
        finish(incomplete());
        return;
    }
    if (reply->bytesAvailable()) {
        QPointer<DownloadJob> self(this);
        readBody();
        if (!self || state != Phase::Receiving) return;
    }
    reply.clear();
    if (!edition.matchesReceivedBytes(bytes)) {
        finish(incomplete());
        return;
    }
    if (!readerClosed()) {
        finish(uiMessage("the_book_is_open_in_the_built_in_reader_close_it_and_retry_the_download"));
        return;
    }
    checkPrevious();
}

void DownloadJob::checkPrevious() {
    if (!enter(Phase::Checking, uiMessage("checking_the_book_file"))) return;
    const auto backup = previous.value("previousPdf").toObject();
    const bool pdf = previous.value("format") == "pdf";
    const auto backupPath = pdf && backup.value("format") == "pdf" && pdfBackup == PdfBackup::Preserve
        ? RegistryStorage::availableRecord(scope, id, backup) : QString{};
    activeTask = files.submit(this, [path = oldFile, pdf, backupPath, backup, next = hash.result().toHex()](const FileCancellation &cancel) {
        // A PDF may become the recovery copy. Recheck its actual bytes, even on FAT.
        const auto digest = pdf ? digestFile(path, cancel) : cachedDigest(path, cancel);
        const bool intact = digest != next && !backupPath.isEmpty() && backupPath != path &&
            digestFile(backupPath, cancel) == backup.value("sha256").toString().toLatin1();
        return std::make_pair(digest, intact);
    }, [this](const auto &checked, bool cancelled) {
        if (cancelled || !acceptContext()) return;
        previousChecked(checked.first, checked.second);
    });
}

void DownloadJob::previousChecked(const QByteArray &digest, bool backupIntact) {
    if (!readerClosed()) {
        finish(uiMessage("close_the_book_in_the_built_in_reader_and_retry_the_download"));
        return;
    }
    if (previous.value("format") == "pdf" && oldStamp.valid && digest.isEmpty()) {
        finish(uiMessage("could_not_save_the_download_result_the_previous_book_is_still_available"));
        return;
    }
    const auto newHash = hash.result().toHex();
    if (!result.first && !registry.needsRecovery(id) && previous.value("sha256").toString().toLatin1() == newHash &&
        previous.value("format").toString("epub") == edition.format && digest == newHash &&
        !RegistryStorage::availableRecord(scope, id, previous).isEmpty()) {
        if (previous.contains("remoteFileChanged")) {
            auto repaired = DownloadRecord::update(previous, {}, {"remoteFileChanged", "mergedInto"});
            DownloadRecord::clearFileErrors(repaired);
            if (fileStamp(recordPath) != registryStamp || !registry.saveRecord(id, repaired)) {
                finish(uiMessage("could_not_save_the_download_result_the_previous_book_is_still_available"));
                return;
            }
        }
        result.unchanged = true;
        finish(uiMessage("book_already_downloaded"), true);
        return;
    }
    const DownloadRecord::RegisteredCopy copy{
        result.book.value("id").toInt(), edition.id, QFileInfo(finalPath).fileName(),
        directory == scope ? QString{} : directory, edition.format, newHash, bytes};
    record = copy.record(previous, result.book);
    // Neither structural validation nor launching the reader proves a PDF is
    // readable. Preserve a matching backup until the user chooses the current
    // copy instead. If the backup was lost, protect the current intact file.
    if (previous.value("format") == "pdf" && oldStamp.valid && digest != newHash) {
        const bool intact = !previous.value("invalid").toBool() && digest == previous.value("sha256").toString().toLatin1();
        if (intact && (pdfBackup == PdfBackup::ReplaceWithCurrent || !backupIntact))
            record["previousPdf"] = identity(previous);
    }
    if (!usableDirectory(scope, directory)) {
        finish(uiMessage("could_not_save_the_book"));
        return;
    }
    stage();
}

void DownloadJob::stage() {
    if (!enter(Phase::Staging, uiMessage("checking_the_book_file"))) return;
    QJsonObject transfer{{"fileId", edition.id.value}, {"previous", identity(previous)}, {"next", identity(record)}};
    // Shared download directories cannot be swept for orphans. Journal the
    // superseded backup so a crash after the record switch is recoverable.
    const auto older = previous.value("previousPdf").toObject();
    if (older.value("format") == "pdf" && older != record.value("previousPdf").toObject() &&
        !registry.recordFile(id, older).isEmpty())
        transfer["retiredPdf"] = identity(older);
    const auto journalBytes = QJsonDocument(transfer).toJson();

    // The reply has finished. Only the worker accesses the file from now on.
    // Keep an extra reference in the GUI delivery until the worker has returned.
    auto file = std::move(output);
    activeTask = files.submit(this, [file, journal = journal, journalBytes, recordPath = recordPath,
                                     staging = staging, format = edition.format](const FileCancellation &cancel) {
        StageResult stage;
        if (fileCancelled(cancel) || !makeDurableDirectory(QFileInfo(journal).absolutePath(), &stage.error) ||
            !makeDurableDirectory(QFileInfo(recordPath).absolutePath(), &stage.error)) return stage;
        const auto saved = saveDurable(journal, journalBytes);
        stage.error = saved.detail;
        stage.journal = saved.state == FileCommitState::Complete;
        if (!stage.journal || fileCancelled(cancel)) return stage;
        const auto staged = commitFile(*file);
        stage.error = staged.detail;
        if (staged.state != FileCommitState::Complete || fileCancelled(cancel)) return stage;
        const auto stamp = fileStamp(staging);
        if (stamp.valid) {
            stage.invalidContent = !validContent(staging, format, cancel);
            if (!stage.invalidContent && fileStamp(staging) == stamp) stage.stamp = stamp;
        }
        return stage;
    }, [this, file](const StageResult &stage, bool cancelled) {
        if (file->isOpen()) file->cancelWriting();
        if (cancelled || !acceptContext()) return;
        if (!stage.stamp.valid) {
            if (stage.invalidContent && oldStamp.valid && !result.first) {
                finish(uiMessage("the_saved_book_is_damaged_the_previous_book_is_still_available"));
                return;
            }
            if (diagnostic) diagnostic("transfer.persistence_failed", {{"stage", "journal_or_staging"}, {"detail", stage.error}});
            finish(uiMessage(stage.journal ? "could_not_save_the_book" :
                             "could_not_save_the_download_journal_the_previous_book_is_still_available"));
            return;
        }
        if (fileStamp(staging) != stage.stamp || !usableDirectory(scope, directory) || !readerClosed()) {
            finish(uiMessage("could_not_save_the_book"));
            return;
        }
        promote(stage.stamp);
    });
}

void DownloadJob::promote(const FileStamp &stamp) {
    if (!enter(Phase::Moving, uiMessage("checking_the_book_file"))) return;
    activeTask = files.submit(this, [source = staging, destination = finalPath, stamp,
                                     digest = hash.result().toHex()](const FileCancellation &cancel) {
        if (fileCancelled(cancel) || fileStamp(source) != stamp ||
            moveDurable(source, destination).state != FileCommitState::Complete) return FileStamp{};
        const auto saved = fileStamp(destination);
        if (!saved.valid || cachedDigest(destination, cancel) != digest || fileStamp(destination) != saved)
            return FileStamp{};
        return saved;
    }, [this](const FileStamp &saved, bool cancelled) {
        if (cancelled || !acceptContext()) return;
        if (!saved.valid || fileStamp(finalPath) != saved || !readerClosed()) {
            finish(uiMessage("the_saved_book_is_damaged_the_previous_book_is_still_available"));
            return;
        }
        commit(saved);
    });
}

void DownloadJob::commit(const FileStamp &stamp) {
    if (fileStamp(recordPath) != registryStamp || !registry.reserveRecordWrite(id, revision)) {
        finish(staleOperation());
        return;
    }
    state = Phase::Committing;
    activeTask = files.submit(this, [path = recordPath, record = record, stamp, destination = finalPath,
                                     old = oldFile, before = oldStamp, expected = registryStamp](const FileCancellation &cancel) {
        if (fileCancelled(cancel) || fileStamp(destination) != stamp || fileStamp(old) != before ||
            fileStamp(path) != expected)
            return RecordResult{{FileCommitState::FailedBeforeReplace, "file changed"}, {}};
        const auto json = QJsonDocument(record).toJson();
        if (json.size() > maxJson) return RecordResult{{FileCommitState::FailedBeforeReplace, "record too large"}, {}};
        return RecordResult{saveDurable(path, json), fileStamp(path)};
    }, [this, stamp](const RecordResult &saved, bool cancelled) {
        registry.finishDownloadWrite(id, recordPath, saved.write.state);
        if (!acceptContext()) return;
        if (cancelled || saved.write.state != FileCommitState::Complete || !saved.stamp.valid ||
            fileStamp(recordPath) != saved.stamp || fileStamp(finalPath) != stamp) {
            if (diagnostic) diagnostic("transfer.persistence_failed", {{"stage", "registry"}, {"detail", saved.write.detail}});
            finish(uiMessage("download_record_not_saved_the_previous_book_is_still_available"));
            return;
        }
        registry.publishDownload(id, record, stamp);
        result.path = finalPath;
        finish(uiMessage("book_downloaded_and_available_offline"), true);
    });
    // Reserve and submit before notification. A synchronous cancel must leave the lock in place.
    if (changed) changed(state, uiMessage("checking_the_book_file"));
}
