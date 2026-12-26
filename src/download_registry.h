#pragma once

#include "registry_cleanup.h"
#include "download_record.h"
#include "registry_storage.h"
#include <functional>

// The GUI thread owns the accepted snapshot and serializes changes to each
// account's records. Workers only receive immutable inputs and a reservation.
class DownloadRegistry : public QObject {
public:
    using Diagnostic = RegistryCleanup::Diagnostic;
    struct Context {
        QString scope;
        quint64 generation = 0;
        bool operator==(const Context &) const = default;
    };
    enum class MetadataSource { Page, Detail };
    struct MetadataResult {
        QStringList changed;
        QMap<QString, FileCommitState> outcomes;
        bool ok() const;
    };
    struct Intent {
        QString id, path, profile;
        quint64 generation, revision;
    };
    using IntentDone = std::function<void(const FileCommitResult &, const FileStamp &, bool, const QJsonObject &)>;

    DownloadRegistry(FileExecutor &files, std::function<bool()> busy, Diagnostic log);
    ~DownloadRegistry() override;
    void load(const QString &scope, std::function<void()> ready);
    void invalidateAccount();
    bool loading() const { return bool(scan); }
    bool hasRecords() const { return !snapshot.records.isEmpty(); }
    bool canCleanup() const { return snapshot.cleanup && !loading(); }
    const QString &scope() const { return account.scope; }
    quint64 generation() const { return account.generation; }
    quint64 revision() const { return sequence; }
    quint64 revision(const QString &id) const { return revisions.value(id); }
    QJsonObject record(const QString &id) const { return snapshot.records.value(id).toObject(); }
    const QJsonObject &records() const { return snapshot.records; }
    const QMap<int, QStringList> &index() const { return snapshot.index; }
    const QHash<int, QString> &knownFiles() const { return snapshot.files; }
    void setKnownFile(int id, const QString &path) { snapshot.files[id] = path; }
    QString recordPath(const QString &id) const { return scope()+"/records/"+id+".json"; }
    QString recordFile(const QString &id, const QJsonObject &record) const;
    QJsonObject progressState(const QString &id, const QString &profile) const;

    void storeRecord(const QString &id, const QJsonObject &record);
    bool saveRecord(const QString &id, const QJsonObject &record);
    MetadataResult updateMetadata(const QJsonObject &book, MetadataSource source);
    FileCancellation saveProgressIntent(const Intent &intent, const DownloadRecord::ProgressIntent &action, IntentDone done);
    bool reserveRecordWrite(const QString &id, quint64 expectedRevision);
    void finishDownloadWrite(const QString &id, const QString &path, FileCommitState state);
    bool needsRecovery(const QString &id) const { return awaitingRecovery.contains(id); }
    void publishDownload(const QString &id, const QJsonObject &record, const FileStamp &stamp);
    void blockTransfer(const QString &journal) { maintenance.block(journal); }
    RegistryCleanup &cleanup() { return maintenance; }
    const RegistryCleanup &cleanup() const { return maintenance; }

    std::function<void(const QString &, const QJsonObject &, const QJsonObject &, bool)> changed;
#ifdef BOOKORBIT_TEST_HTTP
    std::function<void()> recordWrite, metadataVisit;
#endif
private:
    FileCommitState save(const QString &id, const QJsonObject &record);
    void indexRecord(const QString &id, const QJsonObject &before, const QJsonObject &after);

    FileExecutor &files;
    Diagnostic log;
    Context account;
    FileCancellation scan;
    RegistryStorage::Snapshot snapshot;
    quint64 sequence = 0;
    QHash<QString, quint64> revisions;
    QSet<QString> pending;
    QSet<QString> awaitingRecovery;
    RegistryCleanup maintenance;
};
