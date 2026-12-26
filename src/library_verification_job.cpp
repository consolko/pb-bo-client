#include "library_verification_job.h"

#include "book_file.h"
#include "bookorbit_session.h"
#include "device.h"
#include "download_record.h"
#include "download_registry.h"
#include <utility>

namespace {
UiMessage staleOperation() {
    return uiMessage("the_file_profile_or_account_changed_retry_the_operation");
}
}

LibraryVerificationJob::LibraryVerificationJob(BookOrbitSession &session, FileExecutor &executor,
                                               DownloadRegistry &registry, QObject *parent)
    : QObject(parent), session(session), files(executor), registry(registry) {}

LibraryVerificationJob::~LibraryVerificationJob() {
    state = Phase::Finished;
    stopPending();
}

void LibraryVerificationJob::stopPending() {
    if (activeTask) activeTask->store(true);
    activeTask.reset();
    if (reply) {
        auto *active = reply.data();
        reply.clear();
        disconnect(active, nullptr, this, nullptr);
        if (!active->isFinished()) active->abort();
    }
}

void LibraryVerificationJob::finish(UiMessage message, Outcome outcome) {
    if (state == Phase::Finished) return;
    state = Phase::Finished;
    result.message = std::move(message);
    result.outcome = outcome;
    QPointer<LibraryVerificationJob> self(this);
    stopPending();
    if (!self) return;
    auto done = std::move(completed);
    if (done) done(std::move(result));
}

void LibraryVerificationJob::cancel() {
    finish(uiMessage("verification_cancelled"), Outcome::Cancelled);
}

bool LibraryVerificationJob::acceptContext() {
    if (state == Phase::Finished) return false;
    if (current && !current()) {
        // A newer operation owns the UI, including its completion signal.
        state = Phase::Finished;
        stopPending();
        return false;
    }
    result.fileCurrent = registry.generation() == generation && registry.scope() == scope &&
                         session.scopeDir() == scope && readerProfile() == profile;
    if (result.fileCurrent && registry.revision(id) == revision) return true;
    finish(staleOperation());
    return false;
}

void LibraryVerificationJob::start(QString fileId, Purpose requested) {
    if (state != Phase::Idle) return;
    state = Phase::Checking;
    purpose = requested;
    id = std::move(fileId);
    generation = registry.generation();
    scope = registry.scope();
    profile = readerProfile();
    revision = registry.revision(id);
    registryStamp = fileStamp(registry.recordPath(id));
    path = registry.recordFile(id, registry.record(id));
    checkLocal();
}

void LibraryVerificationJob::checkLocal() {
    // Both passes must read the file. A cached digest can miss a same-size rewrite on vfat.
    const auto expected = registry.record(id)["bytes"].toDouble();
    activeTask = files.submit(this, [path = path, expected](const FileCancellation &cancel) {
        const auto stamp = fileStamp(path);
        // Refresh the worker cache as well. A repair on FAT can keep the old size and timestamps.
        const auto digest = stamp.valid && stamp.bytes == expected ? cachedDigest(path, cancel, true) : QByteArray{};
        return std::make_pair(stamp, digest);
    }, [this, expected](const auto &checked, bool cancelled) {
        if (state == Phase::Finished) return;
        activeTask.reset();
        if (!acceptContext()) return;
        if (cancelled) { cancel(); return; }
        const auto &[stamp, digest] = checked;
        if (stamp.valid && fileStamp(path) != stamp) { finish(staleOperation()); return; }
        if (stamp.valid && stamp.bytes == expected && digest.isEmpty()) {
            finish(uiMessage("book_read_failed_retry"));
            return;
        }
        const bool valid = !digest.isEmpty() && digest == registry.record(id)["sha256"].toString().toLatin1();
        if (state == Phase::Checking) {
            if (!valid) {
                if (purpose == Purpose::CompareOnly && !digest.isEmpty()) finish({}, Outcome::Different);
                else finish(uiMessage("could_not_verify_the_local_file_is_missing_or_damaged_download_it_again"));
                return;
            }
            localStamp = stamp;
            receive();
        } else if (!valid || stamp != localStamp) {
            finish(uiMessage("could_not_verify_the_local_file_changed_during_verification"));
        } else {
            saveResult();
        }
    });
}

bool LibraryVerificationJob::checkNetwork() {
    QPointer<LibraryVerificationJob> self(this);
    const bool connected = connectNetwork();
    if (!self || !acceptContext()) return false;
    if (connected) return true;
    finish(uiMessage("wi_fi_is_disconnected_connect_to_a_network_and_try_again"));
    return false;
}

void LibraryVerificationJob::receive() {
    if (!checkNetwork()) return;
    state = Phase::Receiving;
    result.bytes = 0;
    hash.reset();
    reply = session.get("/api/v1/books/files/" + id + "/download");
    reply->setReadBufferSize(65536);
    connect(reply, &QNetworkReply::readyRead, this, &LibraryVerificationJob::readBody);
    connect(reply, &QNetworkReply::finished, this, &LibraryVerificationJob::bodyFinished);
}

void LibraryVerificationJob::readBody() {
    if (state != Phase::Receiving || !reply || !reply->isOpen() || result.bytes > maxBook) return;
    while (reply->bytesAvailable() > 0) {
        const auto chunk = reply->read(65536);
        result.bytes += chunk.size();
        if (result.bytes > maxBook) {
            if (!reply->isFinished()) reply->abort();
            return;
        }
        if (chunk.isEmpty()) {
            finish(uiMessage("could_not_verify_the_server_file"));
            return;
        }
        hash.addData(chunk);
    }
}

void LibraryVerificationJob::bodyFinished() {
    if (state != Phase::Receiving || !acceptContext()) return;
    QPointer<LibraryVerificationJob> self(this);
    readBody();
    if (!self || state != Phase::Receiving) return;
    const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto error = reply->error();
    const auto length = reply->header(QNetworkRequest::ContentLengthHeader);
    const auto type = reply->header(QNetworkRequest::ContentTypeHeader).toString().toLower();
    reply.clear();
    if (logEvent) logEvent("library file verification", int(error), code);
    if (!self || state != Phase::Receiving) return;
    if (code == 401 && allowRefresh && session.canRefresh()) {
        refresh();
        return;
    }
    result.unauthorized = code == 401;
    const auto format = registry.record(id)["format"].toString("epub");
    if (error != QNetworkReply::NoError || code != 200 || result.bytes == 0 || result.bytes > maxBook ||
        (length.isValid() && length.toLongLong() != result.bytes) || type.startsWith("application/json") ||
        (type.startsWith("text/html") && format != "html" && format != "htm")) {
        finish(code >= 400 ? uiMessage("verify_server_http_error").arg(code)
                           : uiMessage("could_not_verify_the_server_file"));
        return;
    }
    state = Phase::Rechecking;
    checkLocal();
}

void LibraryVerificationJob::refresh() {
    state = Phase::Refreshing;
    allowRefresh = false;
    QPointer<LibraryVerificationJob> self(this);
    auto notify = changed;
    if (notify) notify(uiMessage("refreshing_session"));
    if (!self || state != Phase::Refreshing || !checkNetwork()) return;
    // The session owns token rotation. A cancelled job must not issue another GET.
    session.refresh([self, observer = QPointer<QObject>(parent()), notify = refreshed]
                    (const BookOrbitSession::JsonResult &response) {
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
        if (self && self->state == Phase::Refreshing && self->acceptContext()) self->receive();
    });
}

void LibraryVerificationJob::saveResult() {
    auto record = registry.record(id);
    const bool different = result.bytes != localStamp.bytes ||
                           hash.result().toHex() != record.value("sha256").toString().toLatin1();
    if (purpose == Purpose::CompareOnly) {
        finish({}, different ? Outcome::Different : Outcome::Match);
        return;
    }
    // Equality of the bytes alone cannot prove membership of a merged book.
    if (positiveId(record.value("mergedInto"))) {
        finish(uiMessage("merged_book_mismatch"), Outcome::Different);
        return;
    }
    if (different) record["remoteFileChanged"] = true;
    else {
        if (fileStamp(path) != localStamp || fileStamp(registry.recordPath(id)) != registryStamp) {
            finish(staleOperation());
            return;
        }
        record.remove("invalid");
        record.remove("remoteFileChanged");
        DownloadRecord::clearFileErrors(record);
    }
    if (!registry.saveRecord(id, record)) {
        // Block sync for a known mismatch even when it could not be persisted.
        if (different) registry.storeRecord(id, record);
        finish(uiMessage("could_not_save_the_verification_result_resolve_the_storage_error_bf59aa"));
        return;
    }
    if (different) finish(uiMessage("the_server_file_differs_progress_sync_is_paused"), Outcome::Different);
    else finish(uiMessage("the_local_file_matches_bookorbit"), Outcome::Match);
}
