#include "registry_cleanup.h"
#include "registry_storage.h"
#include "book_file.h"
#include "device.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QUuid>
#include <unistd.h>
#include <utility>

using RegistryStorage::availableRecord;
using RegistryStorage::recordPath;

namespace {
struct Candidate {
    QString path;
    FileStamp stamp;
    explicit Candidate(const QString &name = {}) : path(name), stamp(name.isEmpty() ? FileStamp{} : fileStamp(name)) {}
    bool unchanged() const { return stamp.valid && fileStamp(path) == stamp; }
};

QString registryPath(const QString &scope, const QString &id) {
    return scope + "/records/" + id + ".json";
}

bool absent(const QString &path) {
    const QFileInfo info(path);
    return !info.exists() && !info.isSymLink();
}
}

struct RegistryCleanup::Transfer {
    QString id;
    Candidate journal, next, previous, staging, retiredPdf;
    QJsonObject replacement, original;
};

struct RegistryCleanup::Candidates {
    QList<Transfer> transfers;
    QList<std::pair<QString, Candidate>> orphans;
    QHash<QString, Proof> selected;
    QSet<QString> retiringPdfs;
    bool pendingPdfCheck = false;

    bool journalsUnchanged(const QString &scope) const {
        const auto directory = scope + "/transfers";
        const QFileInfo info(directory);
        if (absent(directory)) return transfers.isEmpty();
        if (!info.isDir() || !info.isReadable() || info.canonicalFilePath() != directory) return false;
        const auto names = QDir(directory).entryList({"*.json"}, QDir::AllEntries | QDir::NoDotAndDotDot);
        if (names.size() != transfers.size()) return false;
        for (const auto &transfer : transfers)
            if (!transfer.journal.unchanged()) return false;
        return true;
    }
};

RegistryCleanup::RegistryCleanup(FileExecutor &executor, Current context, Diagnostic diagnostic)
    : files(executor), current(std::move(context)), log(std::move(diagnostic)) {}

RegistryCleanup::~RegistryCleanup() {
    if (active) active->store(true);
}

void RegistryCleanup::cancel() {
    const auto task = sequence++;
    if (active) active->store(true);
    active.reset();
    deferred = justCommitted = false;
    if (!running()) return;
    state = State::Cancelled;
    if (log) log("cleanup.cancelled", {{"task", qint64(task)}, {"reason", "account or session changed"}});
}

void RegistryCleanup::reset() {
    cancel();
    durable.clear();
    blockedTransfers.clear();
}

void RegistryCleanup::committed(const QString &id, const QString &file, const FileStamp &stamp) {
    const auto context = current();
    if (!stamp.valid || recordPath(context.scope, id, context.records.value(id).toObject()) != file) return;
    durable[id] = {fileStamp(registryPath(context.scope, id)), stamp};
    // A durable replacement makes earlier failed attempts safe to recheck.
    const auto prefix = context.scope + "/transfers/" + id + "-";
    blockedTransfers.removeIf([&](const QString &path) { return path.startsWith(prefix); });
}

template<class Work, class Done>
void RegistryCleanup::submit(const Context &context, Work work, Done done) {
    state = State::Running;
    const auto task = ++sequence;
    active = files.submit(this, std::move(work),
        [this, task, account = context.generation, scope = context.scope, done = std::move(done)]
        (const auto &result, bool cancelled) {
            if (task != sequence) return;
            active.reset();
            const auto live = current();
            if (cancelled || account != live.generation || scope != live.scope) {
                state = State::Cancelled;
                return;
            }
            state = State::Completed;
            done(live, result);
        });
}

// Discovery grants no delete permission. Validate the entire journal directory
// before considering private orphans, even if a damaged entry sorts last.
RegistryCleanup::Candidates RegistryCleanup::discover(const Context &context, const FileCancellation &cancel) {
    Candidates result;
    const auto &scope = context.scope;
    const auto transfers = scope + "/transfers";
    const QFileInfo info(transfers);
    if ((info.exists() || info.isSymLink()) &&
        (!info.isDir() || !info.isReadable() || info.isSymLink() || info.canonicalFilePath() != transfers)) return {};
    QSet<QString> protectedPaths;
    for (const auto &name : QDir(transfers).entryList({"*.json"}, QDir::AllEntries | QDir::NoDotAndDotDot)) {
        if (fileCancelled(cancel)) return {};
        const Candidate journal(transfers + "/" + name);
        if (!journal.stamp.valid) return {};
        const auto data = readObject(journal.path);
        if (!journal.unchanged() || !positiveId(data["fileId"]) ||
            !data["previous"].isObject() || !data["next"].isObject()) return {};
        const auto id = QString::number(data["fileId"].toInt());
        const auto next = data["next"].toObject(), previous = data["previous"].toObject();
        const auto future = recordPath(scope, id, next);
        const auto old = previous.isEmpty() ? QString{} : recordPath(scope, id, previous);
        const auto older = data["retiredPdf"].toObject();
        const auto retired = older.isEmpty() ? QString{} : recordPath(scope, id, older);
        if (data.contains("retiredPdf") && (previous["format"] != "pdf" || older["format"] != "pdf" ||
            retired.isEmpty() || retired == old || retired == future)) return {};
        const auto stem = name.chopped(5);
        if (future.isEmpty() || (!previous.isEmpty() && old.isEmpty()) ||
            !stem.startsWith(id + "-") || QUuid::fromString(stem.mid(id.size() + 1)).isNull() ||
            next["filename"].toString() != stem + "." + next["format"].toString()) return {};
        const auto staging = scope + "/" + stem + ".part";
        Candidate backup(retired);
        if (backup.stamp.valid) {
            // A user could have edited the old recovery file in the meantime.
            // Only the worker may read the entire file. A missing proof keeps
            // both its journal and its name protected from the orphan sweep.
            if (!cancel) result.pendingPdfCheck = true;
            if (!cancel || backup.stamp.bytes != older["bytes"].toDouble() ||
                digestFile(retired, cancel) != older["sha256"].toString().toLatin1()) backup.stamp = {};
        }
        result.transfers.append({id, journal, Candidate(future), Candidate(old), Candidate(staging),
                                 backup, next, previous});
        protectedPaths.insert(future);
        protectedPaths.insert(old);
        protectedPaths.insert(staging);
        if (!retired.isEmpty()) result.retiringPdfs.insert(retired);
    }

    // Only the private account directory can be swept without a transfer journal.
    static const QRegularExpression owned("^([1-9][0-9]*)(?:-([0-9a-f-]{36}))?\\.([a-z0-9]+)(?:\\.[A-Za-z0-9]+)?$");
    const QDir directory(scope);
    for (const auto &name : directory.entryList(QDir::Files | QDir::NoSymLinks)) {
        if (fileCancelled(cancel)) return {};
        const auto match = owned.match(name);
        if (!match.hasMatch()) continue;
        const auto id = match.captured(1), uuid = match.captured(2), format = match.captured(3);
        if (!RegistryStorage::validId(id) || (!uuid.isEmpty() && QUuid::fromString(uuid).isNull())) continue;
        const auto path = directory.filePath(name);
        if (protectedPaths.contains(path) || result.retiringPdfs.contains(path) ||
            path == recordPath(scope, id, context.records.value(id).toObject())) continue;
        if (format == "part") {
            if (uuid.isEmpty()) continue;
        } else {
            if (fileFormat({{"format", format}}).isEmpty() || !name.endsWith("." + format)) continue;
            if (uuid.isEmpty() && (format != "epub" || !context.records.contains(id))) continue;
        }
        if (context.records.contains(id) && !result.selected.contains(id)) {
            const auto record = context.records.value(id).toObject();
            const auto json = registryPath(scope, id);
            const Proof proof{fileStamp(json), fileStamp(availableRecord(scope, id, record))};
            if (!proof.record.valid || !proof.file.valid || readObject(json) != record || fileStamp(json) != proof.record) continue;
            result.selected.insert(id, proof);
        }
        result.orphans.append({id, Candidate(path)});
    }
    return result;
}

void RegistryCleanup::run(const QString &verifiedFile) {
    if (!verifiedFile.isEmpty()) justCommitted = true;
    const auto context = current();
    deferred = running() || context.busy;
    if (deferred || !context.ready || context.scope.isEmpty()) return;
    if (std::exchange(justCommitted, false)) {
        // Keep the existing download contract: release a closed, superseded
        // copy before returning to the UI when its replacement is already proven.
        const auto candidates = discover(context, {});
        apply(context, candidates);
        if (!candidates.pendingPdfCheck || running()) return;
    }
    submit(context, [context](const FileCancellation &cancel) { return discover(context, cancel); },
           [this](const Context &live, const Candidates &result) {
               if (deferred || live.busy) run();
               else if (live.ready) apply(live, result);
           });
}

void RegistryCleanup::verify(const Context &context, const Transfer &transfer, const QString &selected) {
    const auto id = transfer.id, path = registryPath(context.scope, id);
    const auto record = context.records.value(id).toObject();
    submit(context, [record, path, selected](const FileCancellation &cancel) {
        const Proof proof{fileStamp(path), fileStamp(selected)};
        if (fileCancelled(cancel) || !proof.record.valid || !proof.file.valid || record["invalid"].toBool() ||
            proof.file.bytes != record["bytes"].toDouble() || readObject(path) != record ||
            !validContent(selected, record["format"].toString("epub"), cancel) ||
            digestFile(selected, cancel) != record["sha256"].toString().toLatin1() ||
            fileCancelled(cancel) || !confirmFile(selected) || !confirmFile(path) ||
            fileStamp(path) != proof.record || fileStamp(selected) != proof.file) return Proof{};
        return proof;
    }, [this, id, path, selected, record, journal = transfer.journal](const Context &live, const Proof &proof) {
        if (live.records.value(id).toObject() == record && journal.unchanged()) {
            if (proof.record.valid && fileStamp(path) == proof.record && fileStamp(selected) == proof.file)
                durable[id] = proof;
            else block(journal.path);
        }
        if (log) log("cleanup.finished", {{"task", qint64(sequence)}, {"result", "completed"}});
        run();
    });
}

void RegistryCleanup::apply(const Context &context, const Candidates &candidates) {
    const auto &scope = context.scope;
    const auto task = sequence;
    auto safe = [&](const QString &id, const Transfer *transfer) {
        const auto live = current();
        if (task != sequence || live.generation != context.generation || live.scope != scope ||
            !live.ready || live.busy || live.records.value(id) != context.records.value(id)) return false;
        if (transfer && (blockedTransfers.contains(transfer->journal.path) || !transfer->journal.unchanged())) return false;
        const auto path = registryPath(scope, id);
        if (!live.records.contains(id)) return absent(path);
        const auto selected = availableRecord(scope, id, live.records.value(id).toObject());
        if (selected.isEmpty()) return false;
        const auto proof = transfer ? durable.value(id) : candidates.selected.value(id);
        return proof.record.valid && proof.file.valid &&
               fileStamp(path) == proof.record && fileStamp(selected) == proof.file;
    };
    auto removeUnused = [&](const QString &id, const Candidate &candidate, const Transfer *transfer) {
        const auto &path = candidate.path;
        if (path.isEmpty() || absent(path)) return true;
        // A validated filename always starts with its fileId. Only this record
        // could reference the candidate, including in a shared book directory.
        const auto record = context.records.value(id).toObject();
        if (recordPath(scope, id, record) == path) return false;
        // A recovery copy remains referenced after the transfer journal is
        // retired. This also covers private orphan sweeps on subsequent starts.
        const auto backup = record.value("previousPdf").toObject();
        if (backup.value("format") == "pdf" && recordPath(scope, id, backup) == path) return true;
        for (const auto value : record.value("archivedEditions").toArray()) {
            const auto older = value.toObject();
            if (recordPath(scope, id, older) == path ||
                recordPath(scope, id, older.value("previousPdf").toObject()) == path) return true;
        }
        // A superseded transfer can also name this file as its previous
        // edition. Only the retirement entry carries the fresh digest proof.
        if (candidates.retiringPdfs.contains(path) && (!transfer || transfer->retiredPdf.path != path)) return false;
        return candidate.unchanged() && readerFileState(path) == ReaderFileState::Closed &&
               safe(id, transfer) && candidate.unchanged() && ::unlink(QFile::encodeName(path)) == 0;
    };
    for (const auto &transfer : candidates.transfers) {
        const auto &id = transfer.id;
        const auto record = context.records.value(id).toObject();
        const auto selected = recordPath(scope, id, record);
        const bool registered = selected == transfer.next.path;
        const bool superseded = !selected.isEmpty() && !registered && selected != transfer.previous.path;
        if (registered && !transfer.retiredPdf.path.isEmpty() &&
            record.value("previousPdf").toObject() != transfer.original) continue;
        if (blockedTransfers.contains(transfer.journal.path) || !transfer.journal.unchanged() ||
            (!transfer.original.isEmpty() && selected.isEmpty())) continue;
        if (!record.isEmpty()) {
            const auto &expected = registered ? transfer.replacement : transfer.original;
            if (!superseded && (record["sha256"] != expected["sha256"] || record["bytes"] != expected["bytes"])) continue;
            if (availableRecord(scope, id, record).isEmpty()) continue;
            if (!safe(id, &transfer)) {
                verify(context, transfer, selected);
                return;
            }
        }
        if (!safe(id, &transfer)) continue;
        const bool nextRemoved = registered || removeUnused(id, transfer.next, &transfer);
        const bool oldRemoved = selected == transfer.previous.path || removeUnused(id, transfer.previous, &transfer);
        const bool partRemoved = removeUnused(id, transfer.staging, &transfer);
        // A failed attempt still needs both the current PDF and its backup.
        const bool retired = (!registered && !superseded) || selected == transfer.retiredPdf.path ||
                             removeUnused(id, transfer.retiredPdf, &transfer);
        if (nextRemoved && oldRemoved && partRemoved && retired && safe(id, &transfer)) {
            retire(context, transfer);
            return;
        }
    }
    // A newly created or edited journal may now protect an apparent orphan.
    // Recheck the directory on delivery, not only when the worker enumerated it.
    if (!candidates.orphans.isEmpty() && candidates.journalsUnchanged(scope))
        for (const auto &[id, candidate] : candidates.orphans) removeUnused(id, candidate, nullptr);
}

void RegistryCleanup::retire(const Context &context, const Transfer &transfer) {
    QSet<QString> directories;
    for (const auto &path : {transfer.next.path, transfer.previous.path, transfer.staging.path, transfer.retiredPdf.path})
        if (!path.isEmpty()) directories.insert(QFileInfo(path).absolutePath());
    const auto id = transfer.id;
    const auto record = context.records.value(id);
    submit(context, [directories](const FileCancellation &cancel) {
        for (const auto &directory : directories)
            if (fileCancelled(cancel) || !syncDirectory(directory)) return false;
        return true;
    }, [this, transfer, id, record](const Context &live, bool synced) {
        // No journal deletion on a stale worker snapshot. A new download may
        // have reserved its record while the directory flush was in progress.
        const auto &journal = transfer.journal;
        if (!synced) block(journal.path);
        const auto proof = durable.value(id);
        const auto json = registryPath(live.scope, id);
        const auto selected = availableRecord(live.scope, id, record.toObject());
        const bool stillSelected = record.isUndefined() ? absent(json) :
            proof.record.valid && proof.file.valid && fileStamp(json) == proof.record && fileStamp(selected) == proof.file;
        if (!live.ready || live.busy || live.records.value(id) != record ||
            !stillSelected || !synced || blockedTransfers.contains(journal.path) || !journal.unchanged()) {
            run();
            return;
        }
        if (::unlink(QFile::encodeName(journal.path)) != 0) {
            block(journal.path);
            run();
            return;
        }
        submit(live, [directory = live.scope + "/transfers"](const FileCancellation &cancel) {
            return !fileCancelled(cancel) && syncDirectory(directory);
        }, [this, path = journal.path](const Context &, bool ok) {
            if (!ok) block(path);
            run();
        });
    });
}
