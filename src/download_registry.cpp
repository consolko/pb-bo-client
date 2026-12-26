#include "download_registry.h"
#include "download_record.h"
#include <QJsonDocument>
#include <algorithm>
#include <utility>

DownloadRegistry::DownloadRegistry(FileExecutor &executor, std::function<bool()> busy, Diagnostic diagnostic)
    : files(executor), log(std::move(diagnostic)),
      maintenance(files, [this, busy=std::move(busy)] {
          return RegistryCleanup::Context{scope(), generation(), records(), canCleanup(), !pending.isEmpty() || busy()};
      }, log) {}

DownloadRegistry::~DownloadRegistry() {
    if (scan) scan->store(true);
}

void DownloadRegistry::invalidateAccount() {
    ++account.generation;
    maintenance.cancel();
}

void DownloadRegistry::load(const QString &scope, std::function<void()> ready) {
    if (scan) scan->store(true);
    account = {scope, generation()+1};
    maintenance.reset();
    snapshot = {};
    revisions.clear();
    awaitingRecovery.clear();
    // Pending writes keep their full path until the worker replies, even if
    // we switch away from that account and back before the callback runs.
    scan = files.submit(this, [context=account](const FileCancellation &cancel) {
        return RegistryStorage::load(context.scope, cancel);
    }, [this, context=account, ready=std::move(ready)](RegistryStorage::Snapshot result, bool cancelled) {
        if (cancelled || context != account) return;
        snapshot = std::move(result);
        scan.reset();
        ready();
    });
}

QString DownloadRegistry::recordFile(const QString &id, const QJsonObject &record) const {
    return RegistryStorage::recordPath(scope(), id, record);
}

QJsonObject DownloadRegistry::progressState(const QString &id, const QString &profile) const {
    return DownloadRecord::profileState(record(id), DownloadRecord::Section::Progress, profile);
}

void DownloadRegistry::storeRecord(const QString &id, const QJsonObject &next) {
    const auto before = record(id);
    if (before == next || loading() || needsRecovery(id) || pending.contains(recordPath(id))) return;
    revisions[id] = ++sequence;
    snapshot.stamps.remove(id);
    maintenance.invalidate(id);
    indexRecord(id, before, next);
    snapshot.records[id] = next;
    bool fileChanged = false;
    for (const auto key : {"filename","directory","bytes","sha256","invalid"}) {
        if (before[key] == next[key]) continue;
        snapshot.files.remove(id.toInt());
        fileChanged = true;
        break;
    }
    if (changed) changed(id, before, next, fileChanged);
}

void DownloadRegistry::indexRecord(const QString &id,const QJsonObject &before,const QJsonObject &after) {
    auto keys=[](const QJsonObject &record) {
        QSet<int> result;
        if (!record.isEmpty()) {
            result.insert(record["bookId"].toInt());
            result.insert(record["book"].toObject()["id"].toInt());
        }
        return result;
    };
    const auto old=keys(before),next=keys(after);
    for (int key:old-next) {
        snapshot.index[key].removeAll(id);
        if (snapshot.index[key].isEmpty()) snapshot.index.remove(key);
    }
    for (int key:next-old) {
        auto &ids=snapshot.index[key];
        ids.insert(std::lower_bound(ids.begin(),ids.end(),id),id);
    }
}

bool DownloadRegistry::saveRecord(const QString &id, const QJsonObject &next) {
    return save(id, next) == FileCommitState::Complete;
}

FileCommitState DownloadRegistry::save(const QString &id, const QJsonObject &next) {
    const auto path = recordPath(id);
    if (loading() || needsRecovery(id) || pending.contains(path) || recordFile(id, next).isEmpty())
        return FileCommitState::FailedBeforeReplace;
    const auto saved = snapshot.stamps.value(id);
    if (saved.valid && record(id) == next && fileStamp(path) == saved) return FileCommitState::Complete;
    snapshot.stamps.remove(id);
    maintenance.invalidate(id);
#ifdef BOOKORBIT_TEST_HTTP
    if (recordWrite) recordWrite();
#endif
    const auto bytes = QJsonDocument(next).toJson();
    if (bytes.size() > maxJson) return FileCommitState::FailedBeforeReplace;
    const auto result = saveDurable(path, bytes);
    if (result.state == FileCommitState::FailedBeforeReplace) return result.state;
    // The replacement is visible even if its directory sync was not confirmed.
    storeRecord(id, next);
    if (result.state == FileCommitState::Complete) snapshot.stamps[id] = fileStamp(path);
    else if (log) log("record.persistence_failed", {{"state","replaced_unconfirmed"},{"detail",result.detail}});
    return result.state;
}

bool DownloadRegistry::MetadataResult::ok() const {
    return std::all_of(outcomes.cbegin(), outcomes.cend(), [](auto state) { return state == FileCommitState::Complete; });
}

DownloadRegistry::MetadataResult DownloadRegistry::updateMetadata(const QJsonObject &book, MetadataSource source) {
    MetadataResult result;
    const int bookId = book["id"].toInt();
    const auto ids = index().value(bookId);
    for (const auto &id : ids) {
#ifdef BOOKORBIT_TEST_HTTP
        if (metadataVisit) metadataVisit();
#endif
        // Never replay the record captured when the request was sent. An
        // intent or a new edition may have been accepted in the meantime.
        const auto before = record(id);
        if (before["bookId"].toInt() != bookId) continue;
        auto next = before;
        const auto stored = before["book"].toObject();
        auto metadata = stored;
        if (source == MetadataSource::Page) {
            DownloadRecord::applyRating(metadata, book);
            for (const auto key : {"hasCover","coverVersion","readStatus","readingProgress"}) {
                if (!book.contains(key)) continue;
                const auto value = book.value(key);
                metadata[key] = value.isObject() ? DownloadRecord::update(stored.value(key).toObject(), value.toObject()) : value;
            }
        } else {
            metadata = DownloadRecord::mergeBook(stored, book);
            metadata["selectedFile"] = stored.value("selectedFile");
            if (!book.contains("readingProgress")) metadata["readingProgress"] = stored.value("readingProgress");
        }
        next["book"] = metadata;
        const auto state = save(id, next);
        result.outcomes.insert(id, state);
        if (state != FileCommitState::FailedBeforeReplace && before != next) result.changed.append(id);
    }
    return result;
}

bool DownloadRegistry::reserveRecordWrite(const QString &id, quint64 expectedRevision) {
    const auto path = recordPath(id);
    if (loading() || !RegistryStorage::validId(id) || revision(id) != expectedRevision || pending.contains(path)) return false;
    pending.insert(path);
#ifdef BOOKORBIT_TEST_HTTP
    if (recordWrite) recordWrite();
#endif
    return true;
}

FileCancellation DownloadRegistry::saveProgressIntent(const Intent &intent, const DownloadRecord::ProgressIntent &action, IntentDone done) {
    auto next = record(intent.id);
    if (intent.generation != generation() || needsRecovery(intent.id) || intent.path.isEmpty() || recordFile(intent.id, next) != intent.path ||
        !reserveRecordWrite(intent.id, intent.revision)) return {};
    DownloadRecord::setProfileState(next, DownloadRecord::Section::Progress, intent.profile,
        DownloadRecord::withIntent(progressState(intent.id, intent.profile), action));
    const auto path = recordPath(intent.id);
    const auto stamp = fileStamp(intent.path), registryStamp = fileStamp(path);
    return files.submit(this, [file=intent.path, path, next, stamp, registryStamp](const FileCancellation &cancel) {
        const auto bytes = QJsonDocument(next).toJson();
        if (fileCancelled(cancel) || !stamp.valid || fileStamp(file) != stamp || fileStamp(path) != registryStamp || bytes.size() > maxJson)
            return FileCommitResult{FileCommitState::FailedBeforeReplace, "file changed or invalid record"};
        return saveDurable(path, bytes);
    }, [this, intent, path, next, stamp, done=std::move(done)](FileCommitResult result, bool cancelled) {
        pending.remove(path);
        const bool owner = generation() == intent.generation && revision(intent.id) == intent.revision;
        // A profile switch does not undo a write already made for the old
        // profile. The caller must recheck the profile before acting on it.
        if (owner && result.state != FileCommitState::FailedBeforeReplace) {
            storeRecord(intent.id, next);
            if (result.state == FileCommitState::Complete) snapshot.stamps[intent.id] = fileStamp(path);
            else snapshot.stamps.remove(intent.id);
        }
        if (!owner) result = {FileCommitState::FailedBeforeReplace, "record ownership changed"};
        done(result, stamp, cancelled, next);
    });
}

void DownloadRegistry::finishDownloadWrite(const QString &id, const QString &path, FileCommitState state) {
    pending.remove(path);
    if (path != recordPath(id) || state == FileCommitState::FailedBeforeReplace) return;
    // The disk may point to a new book while the UI still offers the old one.
    // Do not write metadata or an intent based on the old copy over that file.
    // Successful publication, a new download or a reload resolves the mismatch.
    awaitingRecovery.insert(id);
    snapshot.stamps.remove(id);
    maintenance.invalidate(id);
}

void DownloadRegistry::publishDownload(const QString &id, const QJsonObject &next, const FileStamp &stamp) {
    awaitingRecovery.remove(id);
    storeRecord(id, next);
    snapshot.stamps[id] = fileStamp(recordPath(id));
    maintenance.committed(id, recordFile(id, next), stamp);
}
