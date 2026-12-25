#include "book_merge_job.h"

#include "bookorbit_session.h"
#include "device.h"
#include "download_record.h"
#include "download_registry.h"
#include "library_verification_job.h"
#include <QJsonArray>
#include <utility>

BookMergeJob::BookMergeJob(BookOrbitSession &session, FileExecutor &executor,
                           DownloadRegistry &registry, QObject *parent)
    : QObject(parent), session(session), files(executor), registry(registry) {}

BookMergeJob::~BookMergeJob() {
    finished = true;
    if (reply && !reply->isFinished()) reply->abort();
}

void BookMergeJob::finish(UiMessage error, bool unauthorized) {
    if (finished) return;
    finished = true;
    auto done = std::move(completed);
    deleteLater();
    if (done) done({std::move(book), std::move(error), unauthorized});
}

bool BookMergeJob::acceptContext() {
    if (finished) return false;
    if ((!current || current()) && registry.generation() == generation && registry.scope() == scope &&
        session.scopeDir() == scope && readerProfile() == profile && registry.revision(id) == revision &&
        !registry.needsRecovery(id) && fileStamp(registry.recordPath(id)) == registryStamp &&
        (path.isEmpty() || fileStamp(path) == localStamp)) return true;
    finish(uiMessage("the_file_profile_or_account_changed_retry_the_operation"));
    return false;
}

void BookMergeJob::start(int source, int target, int fileId) {
    if (finished || !id.isEmpty()) return;
    id = QString::number(fileId);
    generation = registry.generation();
    revision = registry.revision(id);
    scope = registry.scope();
    profile = readerProfile();
    targetId = target;
    previous = registry.record(id);
    registryStamp = fileStamp(registry.recordPath(id));
    if (source <= 0 || target <= 0 || source == target || fileId <= 0 ||
        (!previous.isEmpty() && (previous.value("bookId").toInt() != source ||
                                 previous.value("fileId").toInt() != fileId))) {
        finish(uiMessage("the_server_returned_invalid_book_details"));
        return;
    }
    if (!previous.isEmpty()) {
        path = RegistryStorage::availableRecord(scope, id, previous);
        localStamp = fileStamp(path);
        if (path.isEmpty() || !localStamp.valid || !registryStamp.valid) {
            finish(uiMessage("could_not_verify_the_local_file_is_missing_or_damaged_download_it_again"));
            return;
        }
    }
    if (!acceptContext()) return;
    reply = session.jsonRequest("/api/v1/books/" + QString::number(target), {}, true,
        BookOrbitSession::JsonShape::Object, [self = QPointer<BookMergeJob>(this)](const auto &response) {
            if (!self || !self->acceptContext()) return;
            self->reply.clear();
            if (!response.ok()) {
                self->finish(response.message, response.httpStatus == 401);
                return;
            }
            self->checkBook(response.object);
        });
}

void BookMergeJob::checkBook(const QJsonObject &response) {
    if (response.value("id").toInt() != targetId || !response.value("files").isArray() ||
        !response.value("authors").isArray()) {
        finish(uiMessage("the_server_returned_invalid_book_details"));
        return;
    }
    book = DownloadRecord::detailedBook(response);
    QJsonObject selected;
    for (const auto item : book.value("files").toArray()) {
        const auto candidate = item.toObject();
        if (candidate.value("id").toInt() != id.toInt()) continue;
        if (!selected.isEmpty()) {
            mismatch();
            return;
        }
        selected = candidate;
    }
    const auto edition = Edition::fromJson(selected);
    if (!edition.canDownload() || (!previous.isEmpty() &&
        (edition.format != previous.value("format").toString("epub") ||
         !edition.matchesReceivedBytes(localStamp.bytes)))) {
        mismatch();
        return;
    }
    book["selectedFile"] = selected;
    if (previous.isEmpty()) {
        // A catalog-only card has no local file or journal to reassign.
        finish();
        return;
    }
    auto *check = new LibraryVerificationJob(session, files, registry, this);
    check->completed = [this](const LibraryVerificationJob::Result &result) {
        if (!acceptContext()) return;
        using Outcome = LibraryVerificationJob::Outcome;
        if (result.outcome == Outcome::Match) rebind();
        else if (result.outcome == Outcome::Different) mismatch();
        else finish(result.message, result.unauthorized);
    };
    check->start(id, LibraryVerificationJob::Purpose::CompareOnly);
}

void BookMergeJob::mismatch() {
    if (!acceptContext()) return;
    if (previous.isEmpty()) {
        finish(uiMessage("the_selected_file_is_no_longer_on_the_server_refresh_the_book_details"));
        return;
    }
    const auto blocked = DownloadRecord::update(previous, {{"remoteFileChanged", true}, {"mergedInto", targetId}});
    if (!registry.saveRecord(id, blocked)) {
        registry.storeRecord(id, blocked);
        finish(uiMessage("could_not_save_the_verification_result_resolve_the_storage_error_bf59aa"));
        return;
    }
    finish(uiMessage("merged_book_mismatch"));
}

void BookMergeJob::rebind() {
    // Both full local reads and the server stream matched the registered SHA.
    // Retain unknown fields (including those of the selected edition), all
    // position intents and the original local filename. Only ownership changes.
    auto stored = previous.value("book").toObject();
    stored["id"] = targetId;
    book = DownloadRecord::mergeBook(stored, book);
    const auto updated = DownloadRecord::update(previous, {{"bookId", targetId}, {"book", book}},
                                                 {"remoteFileChanged", "mergedInto"});
    if (!registry.saveRecord(id, updated)) {
        finish(uiMessage("details_received_but_not_saved_for_offline_use"));
        return;
    }
    finish();
}
