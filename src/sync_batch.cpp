#include "sync_batch.h"

#include "bookorbit_session.h"
#include "device.h"
#include "download_registry.h"
#include "progress.h"
#include <QTimer>

SyncBatch::SyncBatch(const BookOrbitSession &session, const DownloadRegistry &registry)
    : session(session), registry(registry) {}

QVariantMap SyncBatch::status() const {
    return {{"running", syncing()}, {"completed", processed}, {"total", total},
            {"stopRequested", kind == Kind::Positions && stopped}};
}

void SyncBatch::start(Kind requested) {
    if (running) return;
    const bool positions = requested == Kind::Positions;
    if (!session.authenticated()) {
        completed(requested, positions ? uiMessage("sign_in_to_sync") : uiMessage("sign_in_to_verify_library_files"), false);
        return;
    }
    const auto &records = registry.records();
    for (auto it = records.begin(); it != records.end(); ++it)
        if (!positions || syncFormat(it.value().toObject()["format"].toString("epub"))) queue.append(it.key());
    if (queue.isEmpty()) {
        completed(requested, positions ? uiMessage("no_downloaded_books_to_sync") : uiMessage("no_downloaded_files_to_verify"), true);
        return;
    }
    kind = requested;
    generation = registry.generation();
    profile = readerProfile();
    running = true;
    stopped = stale = false;
    total = queue.size();
    processed = succeeded = different = errors = 0;
    changed();
    advance();
}

void SyncBatch::stopAfterCurrent() {
    if (!syncing() || stopped) return;
    stopped = true;
    changed();
}

void SyncBatch::cancelVerification() {
    if (verifying()) stopped = true;
}

bool SyncBatch::mayContinue() const {
    return !stopped && !stale && session.authenticated() &&
           generation == registry.generation() && profile == readerProfile();
}

void SyncBatch::advance() {
    if (!mayContinue() || queue.isEmpty()) {
        finish();
        return;
    }
    const auto id = queue.takeFirst();
    const auto book = registry.record(id);
    const auto title = book["book"].toObject()["title"].toString();
    const int index = total - queue.size();
    const auto text = syncing() ? uiMessage("checking_file_1_of_2_3").arg(index).arg(total).arg(title)
        : uiMessage("checking_file_1_of_2_3_4_fileid_5").arg(index).arg(total).arg(title)
            .arg(book["format"].toString("epub").toUpper()).arg(id);
    inFlight = true;
    startFile(kind, id, text);
}

void SyncBatch::fileFinished(FileResult result) {
    if (!running || !inFlight) return;
    inFlight = false;
    if (result == FileResult::Stale) {
        stale = true;
    } else if (result == FileResult::Cancelled) {
        stopped = true;
    } else {
        if (result == FileResult::Success) ++succeeded;
        else if (result == FileResult::Different) ++different;
        else ++errors;
        if (syncing()) {
            ++processed;
            changed(); // A synchronous stop here must also affect the very last file.
        }
    }
    if (!mayContinue() || queue.isEmpty()) {
        finish();
        return;
    }
    betweenFiles();
    // Never start a second file on the stack of a failure or a UI notification.
    QTimer::singleShot(0, this, [this] { advance(); });
}

UiMessage SyncBatch::verificationReport() const {
    const auto heading = stale ? uiMessage("the_file_profile_or_account_changed_retry_the_operation") :
        stopped ? uiMessage("verification_cancelled") :
        !session.authenticated() ? uiMessage("verification_stopped_sign_in_again") : uiMessage("verification_complete");
    return uiMessage("1_files_2_matching_3_different_4_errors_5_unchecked_6_see_book_d_4bf1b3")
        .arg(heading).arg(total).arg(succeeded).arg(different).arg(errors).arg(total - succeeded - different - errors);
}

UiMessage SyncBatch::syncReport(bool success) const {
    const auto groups = summary();
    const auto heading = stale ? uiMessage("the_file_profile_or_account_changed_retry_the_operation") :
        !session.authenticated() ? uiMessage("sync_stopped_sign_in_again") :
        stopped ? uiMessage("sync_stopped_by_user") :
        success ? uiMessage("sync_complete") : uiMessage("sync_completed_with_issues");
    return uiMessage("1_files_completed_2_of_3_books_synced_4_of_5_needs_attention_6_waiting_7")
        .arg(heading).arg(processed).arg(total).arg(groups["synced"].toInt()).arg(groups["total"].toInt())
        .arg(groups["attention"].toInt()).arg(groups["waiting"].toInt());
}

void SyncBatch::finish() {
    queue.clear();
    running = false;
    if (session.authenticated() && (generation != registry.generation() || profile != readerProfile())) stale = true;
    const bool success = mayContinue() && succeeded == total;
    const auto report = kind == Kind::Positions ? syncReport(success) : verificationReport();
    completed(kind, report, success);
}
