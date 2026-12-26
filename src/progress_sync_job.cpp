#include "progress_sync_job.h"

#include "book_file.h"
#include "book_merge_job.h"
#include "device.h"
#include "download_record.h"
#include "download_registry.h"
#include <QDateTime>
#include <QTimer>
#include <utility>

namespace {
using Outcome = ProgressSyncJob::Outcome;

QString statusKey(Outcome outcome) {
    switch (outcome) {
    case Outcome::Unchanged: case Outcome::Applied: case Outcome::Uploaded: case Outcome::BothRead: return "synced";
    case Outcome::Conflict: return "conflict";
    case Outcome::FileChanged: case Outcome::RemoteFileChanged: return "file";
    case Outcome::ReaderOpen: return "reader";
    case Outcome::ReaderUnknown: return "reader_unknown";
    case Outcome::Firmware: return "firmware";
    case Outcome::NoPosition: return "position";
    case Outcome::Pending: return "pending";
    case Outcome::Uncertain: return "uncertain";
    case Outcome::Network: return "network";
    case Outcome::Auth: return "auth";
    case Outcome::NoRemoteProgress: case Outcome::Error: return "error";
    }
    return "error";
}

bool validPercentage(const QJsonValue &value) {
    return value.isDouble() && value.toDouble() >= 0 && value.toDouble() <= 100;
}

Outcome nativeFailure(const UiMessage &error) {
    if (error.code == "native_position_saving_is_unavailable_for_this_firmware") return Outcome::Firmware;
    if (error.code == "the_position_does_not_match_this_book" ||
        error.code == "the_position_was_recognized_but_the_book_percentage_could_not_be_b70578") return Outcome::NoPosition;
    if (error.code == "close_all_books_in_the_built_in_reader_and_retry_sync") return Outcome::ReaderOpen;
    if (error.code == "the_reader_position_or_profile_has_changed_retry_sync" ||
        error.code == "could_not_check_the_reader_state_positions_were_kept_unchanged_try_again") return Outcome::ReaderUnknown;
    if (error.code == "the_file_profile_or_account_changed_retry_the_operation") return Outcome::FileChanged;
    return Outcome::Pending;
}

QJsonObject registrationFile(const QJsonObject &record, const FileStamp &stamp) {
    // Keep the native file identity lossless across a JSON round trip.
    return {{"bookId", record["bookId"]}, {"fileId", record["fileId"]}, {"sha256", record["sha256"]},
            {"format", record["format"].toString("epub")}, {"filename", record["filename"]},
            {"device", QString::number(stamp.device)}, {"inode", QString::number(stamp.inode)},
            {"modified", QString::number(stamp.modified)}, {"changed", QString::number(stamp.changed)}};
}
}

QString ProgressSyncJob::pendingState(const UiMessage &message) {
    // Older clients saved all setter failures as pending. The specific code
    // is still present, sometimes wrapped in a successful download notice.
    const auto cause = message.code == "book_downloaded_progress_result" && !message.params.isEmpty()
        ? UiMessage::fromJson(message.params.first()) : message;
    return statusKey(nativeFailure(cause));
}

bool ProgressSyncJob::Result::success() const {
    return outcome == Outcome::Unchanged || outcome == Outcome::Uploaded || outcome == Outcome::Applied ||
           outcome == Outcome::BothRead || outcome == Outcome::NoRemoteProgress;
}

void ProgressSyncJob::Result::saveStatus(DownloadRegistry &registry, const QString &id) {
    if (!fileCurrent || outcome == Outcome::NoRemoteProgress) return;
    auto record = registry.record(id);
    const auto previous = DownloadRecord::profileState(record, DownloadRecord::Section::Status, profile);
    DownloadRecord::setProfileState(record, DownloadRecord::Section::Status, profile,
        DownloadRecord::update(previous, {{"state", statusKey(outcome)}, {"message", message.toJson()},
            {"at", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}}, {"text"}));
    if (!persistStatus) {
        // A failed intent must not be made durable by a subsequent status write.
        registry.storeRecord(id, record);
    } else if (!registry.saveRecord(id, record)) {
        outcome = Outcome::Error;
        message = uiMessage("could_not_save_the_sync_result_resolve_the_storage_error_and_try_again");
        DownloadRecord::setProfileState(record, DownloadRecord::Section::Status, profile,
            DownloadRecord::update(previous, {{"state", "error"}, {"message", message.toJson()}}, {"text", "at"}));
        registry.storeRecord(id, record);
    }
}

ProgressSyncJob::ProgressSyncJob(BookOrbitSession &session, FileExecutor &executor, DownloadRegistry &registry, QObject *parent)
    : QObject(parent), session(session), files(executor), registry(registry) {}

ProgressSyncJob::~ProgressSyncJob() {
    if (activeTask) activeTask->store(true);
}

void ProgressSyncJob::finish(UiMessage message, Outcome outcome) {
    if (finished) return;
    finished = true;
    activeTask.reset();
    result.outcome = outcome;
    result.message = input.origin == Origin::FirstDownload && outcome != Outcome::NoRemoteProgress
        ? uiMessage("book_downloaded_progress_result").arg(message) : std::move(message);
    result.saveStatus(registry, id);
    auto done = std::move(completed);
    if (done) done(std::move(result));
}

void ProgressSyncJob::stale() {
    // Don't attach the old operation's status to a different profile or record.
    result.fileCurrent = false;
    finish(uiMessage("the_file_profile_or_account_changed_retry_the_operation"));
}

bool ProgressSyncJob::sameAccount() const {
    return registry.generation() == generation && registry.scope() == scope && session.scopeDir() == scope;
}

bool ProgressSyncJob::acceptContext() {
    if (finished) return false;
    if ((current && !current()) || !sameAccount() || readerProfile() != result.profile || registry.revision(id) != revision) {
        stale();
        return false;
    }
    if (fileStamp(path) != stamp) {
        finish(uiMessage("the_local_book_file_changed_during_sync_progress_was_kept_unchanged"), Outcome::FileChanged);
        return false;
    }
    if (snapshotReady) {
        QString actual;
        bool completed = false;
        const auto reader = readerFileState(path);
        if (reader == ReaderFileState::Open) {
            finish(uiMessage("close_the_book_in_the_built_in_reader_and_retry_sync_the_home_bu_e4edc4"), Outcome::ReaderOpen);
            return false;
        }
        if (reader == ReaderFileState::Unknown || !readerPosition(path, &actual, &completed) ||
            actual != position || completed != read) {
            finish(uiMessage("the_reader_state_has_changed_retry_sync"), Outcome::ReaderUnknown);
            return false;
        }
    }
    return true;
}

bool ProgressSyncJob::acceptChoice() {
    if (input.choice == PositionChoice::Automatic) return true;
    if (input.displayed && input.displayed->profile == result.profile && input.displayed->stamp == stamp &&
        input.displayed->local == local && input.displayed->remote == remote && dialogCurrent && dialogCurrent()) return true;
    finish(uiMessage("the_position_changed_while_you_were_choosing_review_the_choices_again"), Outcome::Conflict);
    return false;
}

void ProgressSyncJob::start(Request request) {
    if (finished || !id.isEmpty()) return;
    input = std::move(request);
    id = input.id;
    scope = registry.scope();
    generation = registry.generation();
    revision = registry.revision(id);
    result.profile = readerProfile();
    record = registry.record(id);
    bookId = libraryBookId(record);
    progressRoute = "/api/v1/reading-progress?fileId=" + id;
    if (!session.authenticated()) {
        finish(uiMessage("sign_in_to_sync"), Outcome::Auth);
        return;
    }
    if (record.value("remoteFileChanged").toBool()) {
        finish(uiMessage("the_server_file_differs_progress_sync_is_paused"), Outcome::RemoteFileChanged);
        return;
    }
    if (!syncFormat(record.value("format").toString("epub"))) {
        finish(uiMessage("position_sync_is_available_for_epub_and_supported_fb2_books_you_9f7a76"));
        return;
    }
    path = RegistryStorage::availableRecord(scope, id, record);
    stamp = fileStamp(path);
    if (path.isEmpty() || !stamp.valid) {
        finish(uiMessage("download_a_valid_book_file_before_syncing"), Outcome::FileChanged);
        return;
    }
    // A previous app-info lookup may have failed while Wi-Fi was disconnected.
    if (session.progressWarning().code == "server_info_unavailable" && !connectNetwork()) {
        finish(uiMessage("wi_fi_is_disconnected_connect_to_a_network_and_try_again"), Outcome::Network);
        return;
    }
    if (!acceptContext()) return;
    session.checkProgressSupport([self = QPointer<ProgressSyncJob>(this)](UiMessage error) {
        if (!self || !self->acceptContext()) return;
        if (!error.isEmpty()) self->finish(error);
        else if (self->input.origin == Origin::FirstDownload) self->waitForRegistration(20);
        else if (self->registry.progressState(self->id, self->result.profile).contains("registration")) {
            self->resumingRegistration = true;
            self->waitForRegistration(0);
        } else self->checkLocal();
    });
}

void ProgressSyncJob::waitForRegistration(int attempts) {
    if (!acceptContext()) return;
    if (readerBookIndexed(path)) {
        checkLocal();
        return;
    }
    if (!attempts) {
        if (!resumingRegistration) {
            auto state = registry.progressState(id, result.profile);
            // Until the library indexes the file there is no position to read.
            state["registration"] = QJsonObject{{"file", registrationFile(record, stamp)}, {"position", QJsonValue::Null}};
            if (!persist(state)) return;
        }
        finish(uiMessage("book_registration_pending_sync_later"), Outcome::ReaderUnknown);
        return;
    }
    if (changed) changed(uiMessage("waiting_for_book_registration"));
    QTimer::singleShot(250, this, [this, attempts] { waitForRegistration(attempts - 1); });
}

struct ProgressSyncJob::LocalCheck {
    QByteArray digest;
    QString point;
    PositionInfo info;
    Fb2Snapshot fb;
    bool supported = true, valid = false;
};

void ProgressSyncJob::checkLocal() {
    const auto reader = readerFileState(path);
    if (reader == ReaderFileState::Open) {
        finish(uiMessage("close_the_book_in_the_built_in_reader_and_retry_sync_the_home_bu_e4edc4"), Outcome::ReaderOpen);
        return;
    }
    if (reader == ReaderFileState::Unknown || !readerPosition(path, &position, &read)) {
        finish(uiMessage("could_not_check_the_reader_state_positions_were_kept_unchanged_try_again"), Outcome::ReaderUnknown);
        return;
    }
    snapshotReady = true;
    const bool placeholder = (input.origin == Origin::FirstDownload || resumingRegistration) && position == "pbr:/page?page=0";
    if (resumingRegistration) {
        auto state = registry.progressState(id, result.profile);
        auto registration = state.value("registration").toObject();
        const auto snapshot = registration.value("position");
        registrationNeedsReview = read || (!position.isEmpty() && !placeholder) ||
            registration.value("file").toObject() != registrationFile(record, stamp) ||
            (!snapshot.isNull() && snapshot != position);
        if (!registrationNeedsReview && snapshot.isNull()) {
            registration["position"] = position;
            state["registration"] = registration;
            if (!persist(state)) return;
        }
    }
    activeTask = files.submit(this, [path = path, position = position, placeholder,
                                     isFb2 = record.value("format") == "fb2"](const FileCancellation &cancel) {
        LocalCheck check;
        if (isFb2) {
            check.fb = fb2Index(path);
            check.supported = fb2Calibration(cancel).valid && !bookCfi(path, "pbr:/word?page=0", check.fb).isEmpty();
        }
        if (check.supported && !fileCancelled(cancel)) {
            check.point = bookCfi(path, position, check.fb);
            check.valid = (position.isEmpty() || placeholder || !check.point.isEmpty()) &&
                (check.point.isEmpty() || bookPosition(path, check.point, nullptr, nullptr, nullptr, nullptr, &check.info, check.fb));
        }
        check.digest = cachedDigest(path, cancel);
        return check;
    }, [this](const LocalCheck &check, bool cancelled) {
        if (!cancelled && acceptContext()) localChecked(check);
    });
}

void ProgressSyncJob::localChecked(const LocalCheck &check) {
    if (check.digest != record["sha256"].toString().toLatin1()) {
        finish(uiMessage("download_a_valid_book_file_before_syncing"), Outcome::FileChanged);
        return;
    }
    local = check.point;
    localInfo = check.info;
    fb = check.fb;
    const auto comparePositions = [this, supported = check.supported, valid = check.valid] {
        if (!supported)
            finish(uiMessage("this_fb2_structure_is_not_supported_for_sync_yet_images_tables_p_e1f2b9"), Outcome::NoPosition);
        else if (!valid)
            finish(uiMessage("the_local_position_format_is_unsupported_progress_was_kept_unchanged"), Outcome::NoPosition);
        else compare();
    };
    // The old id can now refer to a merged book. Establish membership before
    // applying a server position or making an outgoing intent durable.
    fetchBook([this, comparePositions](const QJsonObject &book) {
        const auto selected = uniqueBookFile(book, FileId{id.toInt()});
        const auto edition = Edition::fromJson(selected);
        const auto status = book["readStatus"];
        if (!edition.contentRole() || !edition.canSync(record.value("format").toString("epub"))) {
            finish(uiMessage("the_selected_file_is_no_longer_on_the_server_refresh_the_book_details"),
                   Outcome::RemoteFileChanged);
            return;
        }
        if (edition.downloadReason == DownloadReason::InvalidMetadata) {
            finish(uiMessage("the_server_returned_invalid_book_details"));
            return;
        }
        if (!edition.matchesReceivedBytes(stamp.bytes)) {
            // Block immediately. finish() persists the flag together with the
            // status, even if a later GET omits the contradictory size.
            registry.storeRecord(id, DownloadRecord::update(record, {{"remoteFileChanged", true}}));
            finish(uiMessage("the_server_file_differs_progress_sync_is_paused"), Outcome::RemoteFileChanged);
            return;
        }
        const auto stored = record.value("book").toObject();
        if (!positiveId(stored.value("id")) || stored.value("selectedFile").toObject().value("id") != record.value("fileId")) {
            // Restore missing v1 metadata only after the server confirmed a
            // unique matching content file. Keep any existing local fields.
            auto metadata = DownloadRecord::serverBook(book);
            metadata["selectedFile"] = selected;
            auto updated = registry.record(id);
            updated["book"] = DownloadRecord::mergeBook(DownloadRecord::update(stored, {{"id", bookId}}), metadata);
            if (!registry.saveRecord(id, updated)) {
                finish(uiMessage("details_received_but_not_saved_for_offline_use"));
                return;
            }
            if (registry.record(id) != updated) { stale(); return; }
            record = updated;
            revision = registry.revision(id);
            if (!acceptContext()) return;
        }
        if (!read || status.toObject()["status"] != "read") {
            comparePositions();
            return;
        }
        // Both readers finished the book. Retire only outstanding intents,
        // never infer a coordinate or advance the confirmed baseline.
        const auto previous = registry.progressState(id, result.profile);
        const auto state = DownloadRecord::update(DownloadRecord::withoutIntent(previous), {},
            {"conflictLocal", "conflictRemote", "registration"});
        if (state != previous && !persist(state)) return;
        publishBook(status, QJsonValue::Undefined, Outcome::BothRead, uiMessage("book_is_marked_as_read_on_both"));
    });
}

void ProgressSyncJob::request(Route route, const QString &path, Response done, bool renew) {
    if (!connectNetwork()) {
        finish(uiMessage("wi_fi_is_disconnected_connect_to_a_network_and_try_again"), Outcome::Network);
        return;
    }
    const bool upload = route == Route::Upload;
    // A Wi-Fi prompt can process events. Revalidate *after* it, immediately before sending.
    if (!acceptContext() || (upload && !acceptChoice())) return;
    auto handle =
        [self = QPointer<ProgressSyncJob>(this), route, path, done = std::move(done), renew]
        (const BookOrbitSession::JsonResult &response) {
            if (!self || self->finished) return;
            const bool canRefresh = response.httpStatus == 401 && renew && self->session.canRefresh();
            self->result.unauthorized = response.httpStatus == 401 && !canRefresh && self->sameAccount();
            if (!self->acceptContext()) return;
            if (canRefresh) {
                self->refresh(route, path, done);
            } else if (route == Route::Book && response.httpStatus == 404 && response.mergedBookId > 0) {
                self->resolveMerge(response.mergedBookId);
            } else if (!response.ok()) {
                self->finish(response.message, self->result.unauthorized ? Outcome::Auth :
                             route == Route::Upload ? Outcome::Uncertain : Outcome::Error);
            } else if (route == Route::Upload) {
                self->acceptWrite(response.writes.value(self->id.toInt()), done);
            } else if (route == Route::Position || route == Route::Confirmation) {
                const auto entry = ReadingProgress::forFile(response.object, self->id.toInt());
                if (!entry) {
                    self->finish(uiMessage("the_server_returned_invalid_data"),
                                 route == Route::Confirmation ? Outcome::Uncertain : Outcome::Error);
                    return;
                }
                if (route == Route::Position) self->editedAt = entry->editedAt;
                done(entry->position);
            } else {
                done(response.object);
            }
        };
    if (upload) session.writeProgress({{id.toInt(), outgoing, editedAt}}, std::move(handle));
    else session.jsonRequest(path, {}, true, BookOrbitSession::JsonShape::Object, std::move(handle));
}

void ProgressSyncJob::acceptWrite(const ReadingProgress::Result &write, const Response &done) {
    switch (write.status) {
    case ReadingProgress::Status::Saved:
        done(write.entry.position);
        return;
    case ReadingProgress::Status::Uncertain:
        finish(uiMessage("the_server_position_changed_after_upload_check_again"), Outcome::Uncertain);
        return;
    case ReadingProgress::Status::Superseded:
        // The server explicitly rejected this intent. Never reuse a choice made against the older row.
        if (!persist(DownloadRecord::withoutIntent(registry.progressState(id, result.profile)))) return;
        input.choice = PositionChoice::Automatic;
        input.displayed.reset();
        superseded = changedChoice = true;
        compare();
        return;
    }
}

void ProgressSyncJob::refresh(Route route, const QString &path, Response done) {
    if (changed) changed(uiMessage("refreshing_session"));
    if (!connectNetwork()) {
        finish(uiMessage("wi_fi_is_disconnected_connect_to_a_network_and_try_again"), Outcome::Network);
        return;
    }
    if (!acceptContext()) return;
    session.refresh([self = QPointer<ProgressSyncJob>(this), route, path, done = std::move(done)]
                    (const BookOrbitSession::JsonResult &response) {
        if (!self || self->finished) return;
        // Rotation belongs to the account, even if the reader changed
        // while the request was in flight. Only the book action expires.
        if (self->sameAccount()) {
            self->result.unauthorized = response.credentialsRejected;
            if (response.ok() && self->refreshed) self->refreshed();
        }
        if (!self || !self->acceptContext()) return;
        if (!response.ok()) {
            self->finish(response.message, response.credentialsRejected ? Outcome::Auth : Outcome::Error);
            return;
        }
        if (route == Route::Upload) {
            // Even a 401 is not permission to replay a write. Reconcile on the next sync.
            self->finish(uiMessage("session_restored_retry_sync_the_previous_position_was_not_sent_again"),
                         Outcome::Uncertain);
        } else {
            self->request(route, path, done, false);
        }
    });
}

void ProgressSyncJob::resolveMerge(int targetId) {
    auto *merge = new BookMergeJob(session, files, registry, this);
    merge->current = [this] { return !finished && (!current || current()); };
    merge->completed = [this, targetId](const BookMergeJob::Result &moved) {
        if (finished) return;
        result.unauthorized = moved.unauthorized;
        const auto latest = registry.record(id);
        const bool blocked = latest.value("mergedInto").toInt() == targetId;
        if (moved.ok() || blocked) {
            record = latest;
            revision = registry.revision(id);
            bookId = libraryBookId(record);
        }
        if (!acceptContext()) return;
        // A displayed conflict belongs to the old owner. A fresh action will
        // compare positions again without replaying the previous decision.
        if (moved.ok()) finish(uiMessage("merged_book_sync_again"));
        else finish(moved.error, blocked ? Outcome::RemoteFileChanged : Outcome::Error);
    };
    merge->start(bookId, targetId, id.toInt());
}

void ProgressSyncJob::fetchBook(Response done) {
    request(Route::Book, "/api/v1/books/" + QString::number(bookId), [this, done = std::move(done)](const QJsonObject &book) {
        const auto status = book.value("readStatus");
        if (book["id"].toInt() != bookId || bookFiles(book).isEmpty() ||
            (!status.isNull() && !status.isUndefined() && !status.isObject())) {
            finish(uiMessage("the_server_returned_invalid_book_details"));
            return;
        }
        done(book);
    });
}

void ProgressSyncJob::compare() {
    // Every attempt, including recovery after an uncertain PUT, starts with a fresh GET.
    request(Route::Position, progressRoute, [this](const QJsonObject &response) { analyze(response); });
}

struct ProgressSyncJob::RemoteCheck {
    QByteArray digest;
    QString point;
    PositionInfo info;
    bool valid = true, equal = false, localBaseEqual = false, remoteBaseEqual = false;
};

void ProgressSyncJob::analyze(const QJsonObject &response) {
    if ((!response["cfi"].isNull() && !response["cfi"].isString()) || !validPercentage(response["percentage"])) {
        finish(uiMessage("invalid_progress_response_expected_a_cfi_and_a_percentage_from_0_2d14d6"));
        return;
    }
    remote = response;
    const auto progress = registry.progressState(id, result.profile);
    activeTask = files.submit(this, [path = path, local = local, remoteCfi = remote["cfi"].toString(),
                                     progress, fb = fb](const FileCancellation &cancel) {
        RemoteCheck check;
        check.point = remoteCfi;
        if (!remoteCfi.isEmpty())
            check.valid = bookPosition(path, remoteCfi, nullptr, &check.point, nullptr, nullptr, &check.info, fb);
        if (check.valid && !fileCancelled(cancel)) {
            check.equal = local == check.point || sameBookPosition(path, local, check.point, false, fb);
            if (!check.equal) {
                const auto localBase = progress["localBase"].toString();
                const auto remoteBase = progress["remoteBase"].toObject()["cfi"].toString();
                check.localBaseEqual = local == localBase || sameBookPosition(path, local, localBase, false, fb);
                check.remoteBaseEqual = remoteCfi == remoteBase || sameBookPosition(path, remoteCfi, remoteBase, true, fb);
            }
        }
        check.digest = cachedDigest(path, cancel);
        return check;
    }, [this](const RemoteCheck &analysis, bool cancelled) {
        if (!cancelled && acceptContext()) decide(analysis);
    });
}

void ProgressSyncJob::decide(const RemoteCheck &analysis) {
    if (analysis.digest != record["sha256"].toString().toLatin1()) {
        finish(uiMessage("the_local_book_file_changed_during_sync_progress_was_kept_unchanged"), Outcome::FileChanged);
        return;
    }
    if (!analysis.valid) {
        finish(uiMessage("could_not_match_the_server_cfi_to_this_book_progress_was_kept_unchanged"), Outcome::NoPosition);
        return;
    }
    cfi = analysis.point;
    const bool other = hasOtherCoordinates(remote), page = hasPageNumber(remote);
    const bool empty = cfi.isEmpty() && remote["percentage"].toDouble() == 0 && !page && !other;
    if ((input.origin == Origin::FirstDownload || resumingRegistration) && empty) {
        if (resumingRegistration) {
            auto progress = registry.progressState(id, result.profile);
            progress.remove("registration");
            if (persist(progress)) finish(uiMessage("progress_unchanged"), Outcome::Unchanged);
            return;
        }
        finish(uiMessage("book_downloaded_and_available_offline"), Outcome::NoRemoteProgress);
        return;
    }
    if (cfi.isEmpty() && !empty) {
        finish(uiMessage("the_server_has_progress_without_an_exact_cfi_automatic_sync_is_n_df1162"), Outcome::NoPosition);
        return;
    }
    const auto state = registry.progressState(id, result.profile);
    if (analysis.equal) {
        if (persist(DownloadRecord::confirmedProgress(state, result.profile, local, remote)))
            updateBook(Outcome::Unchanged, uiMessage("progress_synced"));
        return;
    }
    const bool known = state.contains("profile") && state.contains("localBase") && state["remoteBase"].isObject();
    const bool localChanged = known ? !analysis.localBaseEqual : !local.isEmpty();
    const bool remoteChanged = known ? !analysis.remoteBaseEqual : !empty;
    SyncDecision action = decideSync(known, localChanged, remoteChanged);
    if (input.choice != PositionChoice::Automatic) {
        const auto &shown = input.displayed;
        changedChoice = !shown || shown->profile != result.profile || shown->stamp != stamp ||
                        shown->local != local || shown->remote != remote;
        if (changedChoice) action = SyncDecision::Conflict;
        else action = input.choice == PositionChoice::Reader ? SyncDecision::Upload : SyncDecision::ApplyRemote;
    } else action = registrationNeedsReview ? SyncDecision::Conflict : recoverSync(action, state, local, remote);
    if (superseded && action == SyncDecision::Upload) action = SyncDecision::Conflict;
    if (action == SyncDecision::Unchanged) {
        if (persist(state)) updateBook(Outcome::Unchanged, uiMessage("progress_unchanged"));
        return;
    }
    if (action == SyncDecision::Conflict && (input.origin == Origin::Batch || !dialogCurrent || !dialogCurrent())) {
        saveConflict();
        return;
    }
    if (action == SyncDecision::ApplyRemote && cfi.isEmpty()) {
        finish(uiMessage("the_server_has_no_exact_position_to_open"), Outcome::NoPosition);
        return;
    }
    if (action == SyncDecision::Upload && (local.isEmpty() || other || page)) {
        finish(page ? uiMessage("the_server_position_includes_a_page_number_upload_stopped_to_preserve_it") :
               other ? uiMessage("the_server_record_contains_other_reading_coordinates_upload_stop_23d8ab") :
                       uiMessage("no_exact_position_on_the_reader_yet"), Outcome::NoPosition);
        return;
    }
    if (action == SyncDecision::Upload && (!ReadingProgress::validCfi(local) || editedAt.isEmpty())) {
        finish(uiMessage(editedAt.isEmpty() ? "progress_missing_timestamp" : "progress_cfi_too_long"), Outcome::NoPosition);
        return;
    }
    prepare(action, analysis.info);
}

struct ProgressSyncJob::PreparedSync {
    PreparedReaderPosition reader;
    QVariantList choices;
    double percentage = 0;
    bool estimate = false, review = false;
};

void ProgressSyncJob::prepare(SyncDecision action, const PositionInfo &remoteInfo) {
#ifdef BOOKORBIT_TEST_HTTP
    if (preparing) preparing(action);
#endif
    const bool checkOpening = resumingRegistration && action == SyncDecision::ApplyRemote && input.choice == PositionChoice::Automatic;
    auto history = checkOpening ? readerRecentsTask({path}, result.profile) : nullptr;
    activeTask = files.submit(this, [action, path = path, localInfo = localInfo, remoteInfo, cfi = cfi,
                                     history = std::move(history), profile = result.profile,
                                     stamp = stamp, fb = fb](const FileCancellation &cancel) {
        PreparedSync prepared;
        if (fileCancelled(cancel) || fileStamp(path) != stamp) return prepared;
        if (history) {
            const auto snapshot = history(cancel);
            const auto entry = snapshot.files.value(path);
            prepared.review = !snapshot.available || snapshot.profile != profile || entry.bookId <= 0 || entry.openTime != 0;
        }
        if (action == SyncDecision::Upload) {
            prepared.estimate = positionEstimate(path, localInfo, &prepared.percentage);
        } else if (action == SyncDecision::ApplyRemote && !prepared.review) {
            prepared.reader = prepareReaderPosition(path, cfi, cancel, fb);
        } else {
            for (const bool useLocal : {true, false}) {
                const auto &info = useLocal ? localInfo : remoteInfo;
                auto preview = info.context;
                double percentage = 0;
                preview["valid"] = !fileCancelled(cancel) && positionEstimate(path, info, &percentage);
                preview["local"] = useLocal;
                preview["percentageValue"] = percentage;
                preview["empty"] = info.point.isEmpty();
                prepared.choices.append(preview);
            }
        }
        return prepared;
    }, [this, action](const PreparedSync &prepared, bool cancelled) {
        if (!cancelled && acceptContext()) perform(prepared.review ? SyncDecision::Conflict : action, prepared);
    });
}

bool ProgressSyncJob::persist(const QJsonObject &state, UiMessage error) {
    auto updated = registry.record(id);
    DownloadRecord::setProfileState(updated, DownloadRecord::Section::Progress, result.profile, state);
    if (!registry.saveRecord(id, updated)) {
        finish(error);
        return false;
    }
    if (registry.record(id) != updated) {
        stale();
        return false;
    }
    revision = registry.revision(id);
    return true;
}

void ProgressSyncJob::saveConflict(QVariantList previews) {
    auto state = DownloadRecord::withoutIntent(registry.progressState(id, result.profile));
    state["conflictLocal"] = local;
    state["conflictRemote"] = remote;
    if (!persist(state)) return;
    if (input.origin != Origin::Batch && dialogCurrent && dialogCurrent())
        result.conflict = Conflict{local, result.profile, remote, stamp, std::move(previews)};
    finish(changedChoice ? uiMessage("the_position_changed_while_you_were_choosing_review_the_choices_again")
                         : uiMessage("choose_a_reading_position"), Outcome::Conflict);
}

void ProgressSyncJob::perform(SyncDecision action, const PreparedSync &prepared) {
    if (action == SyncDecision::Conflict) {
        saveConflict(prepared.choices);
        return;
    }
    if (!acceptChoice()) return;
    if (action == SyncDecision::ApplyRemote) {
        saveIntent(DownloadRecord::ApplyRemote{remote, local},
                   [this, reader = prepared.reader] { applyRemote(reader); });
        return;
    }
    if (!prepared.estimate) {
        finish(uiMessage("the_position_was_recognized_but_the_book_percentage_could_not_be_68fd96"), Outcome::NoPosition);
        return;
    }
    outgoing = {{"source", "text"}, {"cfi", local}, {"pageNumber", QJsonValue::Null}, {"percentage", prepared.percentage}};
    saveIntent(DownloadRecord::Upload{outgoing}, [this] {
        request(Route::Upload, "/api/v1/reading-progress", [this](const QJsonObject &) {
            request(Route::Confirmation, progressRoute, [this](const QJsonObject &confirmed) { confirmUpload(confirmed); });
        });
    });
}

void ProgressSyncJob::saveIntent(const DownloadRecord::ProgressIntent &action, std::function<void()> confirmed) {
    const DownloadRegistry::Intent intent{id, path, result.profile, generation, revision};
    activeTask = registry.saveProgressIntent(intent, action,
        [self = QPointer<ProgressSyncJob>(this), confirmed = std::move(confirmed)]
        (const FileCommitResult &write, const FileStamp &file, bool cancelled, const QJsonObject &expected) {
            if (!self || self->finished) return;
            if (self->generation != self->registry.generation() || self->result.profile != readerProfile()) {
                self->stale();
                return;
            }
            if (cancelled || write.state != FileCommitState::Complete) {
                if (self->diagnostic) self->diagnostic("progress.persistence_failed",
                    {{"state", write.state == FileCommitState::ReplacedUnconfirmed ? "replaced_unconfirmed" : "failed_before_replace"},
                     {"detail", write.detail}});
                self->result.persistStatus = false;
                self->finish(uiMessage("could_not_save_progress_retry_sync"));
                return;
            }
            // Publishing the intent can synchronously trigger another change.
            // Only adopt the revision belonging to this exact intent.
            if (file != self->stamp || self->registry.record(self->id) != expected) {
                self->stale();
                return;
            }
            self->revision = self->registry.revision(self->id);
            if (self->acceptContext() && self->acceptChoice()) confirmed();
        });
    if (!activeTask) stale();
}

void ProgressSyncJob::applyRemote(const PreparedReaderPosition &prepared) {
    const auto error = saveReaderPosition(path, position, prepared, result.profile);
    if (!error.isEmpty()) {
        finish(error, nativeFailure(error));
        return;
    }
    // The native setter has replaced the snapshot we verified before the call.
    snapshotReady = false;
    if (persist(DownloadRecord::confirmedProgress(registry.progressState(id, result.profile), result.profile, cfi, remote)))
        updateBook(Outcome::Applied, uiMessage("position_saved_open_the_book_from_the_built_in_library"));
}

void ProgressSyncJob::confirmUpload(const QJsonObject &confirmed) {
    if (confirmed["cfi"].toString() != local || !validPercentage(confirmed["percentage"])) {
        finish(uiMessage("the_server_position_changed_after_upload_check_again"), Outcome::Uncertain);
        return;
    }
    if (!persist(DownloadRecord::confirmedProgress(registry.progressState(id, result.profile), result.profile, local, confirmed),
                 uiMessage("uploaded_but_the_result_could_not_be_saved_check_again"))) return;
    remote = confirmed;
    updateBook(Outcome::Uploaded, uiMessage("progress_sent_to_bookorbit"));
}

void ProgressSyncJob::updateBook(Outcome outcome, const UiMessage &message) {
    fetchBook([this, outcome, message](const QJsonObject &book) {
        const auto variants = bookFiles(book);
        auto primary = variants.first().toObject();
        for (const auto &file : variants) {
            if (file.toObject()["role"] == "primary") { primary = file.toObject(); break; }
        }
        auto publish = [this, status = book["readStatus"], outcome, message](const QJsonObject &progress) {
            if (!validPercentage(progress["percentage"])) {
                finish(uiMessage("the_server_returned_invalid_data"));
                return;
            }
            publishBook(status, progress["percentage"], outcome, message);
        };
        // The catalog percentage always belongs to the primary edition.
        if (primary["id"].toInt() == id.toInt()) publish(remote);
        else request(Route::Primary, "/api/v1/reading-progress?bookId=" + QString::number(bookId),
                     [this, publish, primaryId = primary["id"].toInt()](const QJsonObject &response) {
            const auto entry = ReadingProgress::forFile(response, primaryId, true);
            if (!entry) finish(uiMessage("the_server_returned_invalid_data"));
            else publish(entry->position);
        });
    });
}

void ProgressSyncJob::publishBook(QJsonValue status, QJsonValue percentage, Outcome outcome, const UiMessage &message) {
    result.metadata = {{"id", bookId}};
    if (!percentage.isUndefined()) result.metadata["readingProgress"] = percentage;
    if (!status.isUndefined()) result.metadata["readStatus"] = status;
    const auto saved = registry.updateMetadata(result.metadata, DownloadRegistry::MetadataSource::Page);
    if (saved.ok()) finish(message, outcome);
    else finish(uiMessage("details_received_but_not_saved_for_offline_use"));
}
