#pragma once

#include "bookorbit_session.h"
#include "download_record.h"
#include "progress.h"
#include "sync_decision.h"
#include <QPointer>
#include <functional>
#include <optional>

class DownloadRegistry;

// One attempt, including registration after a first download. No window or
// network objects cross the file worker boundary.
class ProgressSyncJob : public QObject {
public:
    enum class Origin { User, Batch, FirstDownload };
    struct Conflict {
        QString local, profile;
        QJsonObject remote;
        FileStamp stamp;
        QVariantList previews;
    };
    struct Request {
        QString id;
        Origin origin = Origin::User;
        PositionChoice choice = PositionChoice::Automatic;
        std::optional<Conflict> displayed;
    };
    enum class Outcome {
        Unchanged, Uploaded, Applied, BothRead, NoRemoteProgress, Conflict,
        FileChanged, RemoteFileChanged, ReaderOpen, ReaderUnknown, Firmware, NoPosition,
        Pending, Uncertain, Network, Auth, Error
    };
    struct Result {
        Outcome outcome = Outcome::Error;
        UiMessage message;
        QString profile;
        QJsonObject metadata;
        std::optional<Conflict> conflict;
        bool fileCurrent = true;
        bool persistStatus = true;
        bool unauthorized = false;
        bool success() const;
        void saveStatus(DownloadRegistry &registry, const QString &id);
    };

    ProgressSyncJob(BookOrbitSession &session, FileExecutor &executor, DownloadRegistry &registry, QObject *parent);
    ~ProgressSyncJob() override;
    void start(Request request);
    FileCancellation task() const { return activeTask; }
    static QString pendingState(const UiMessage &message);

    std::function<bool()> current, dialogCurrent;
    std::function<void(UiMessage)> changed;
    std::function<void()> refreshed;
    std::function<void(QString, QJsonObject)> diagnostic;
    std::function<void(Result)> completed;
#ifdef BOOKORBIT_TEST_HTTP
    std::function<void(SyncDecision)> preparing;
#endif

private:
    struct LocalCheck;
    struct RemoteCheck;
    struct PreparedSync;
    using Response = std::function<void(const QJsonObject &)>;
    enum class Route { Position, Upload, Confirmation, Book, Primary };
    void request(Route route, const QString &path, Response done, bool renew = true);
    void refresh(Route route, const QString &path, Response done);
    void waitForRegistration(int attempts);
    void checkLocal();
    void localChecked(const LocalCheck &checked);
    void fetchBook(Response done);
    void resolveMerge(int targetId);
    void compare();
    void acceptWrite(const ReadingProgress::Result &write, const Response &done);
    void analyze(const QJsonObject &response);
    void decide(const RemoteCheck &analysis);
    void prepare(SyncDecision action, const PositionInfo &remoteInfo);
    void perform(SyncDecision action, const PreparedSync &prepared);
    void saveConflict(QVariantList previews = {});
    void saveIntent(const DownloadRecord::ProgressIntent &action, std::function<void()> confirmed);
    void applyRemote(const PreparedReaderPosition &prepared);
    void confirmUpload(const QJsonObject &confirmed);
    void updateBook(Outcome outcome, const UiMessage &message);
    void publishBook(QJsonValue status, QJsonValue percentage, Outcome outcome, const UiMessage &message);

    bool sameAccount() const;
    bool acceptContext();
    bool acceptChoice();
    bool persist(const QJsonObject &state, UiMessage error = uiMessage("could_not_save_progress_retry_sync"));
    void stale();
    void finish(UiMessage message, Outcome outcome = Outcome::Error);

    BookOrbitSession &session;
    FileExecutor &files;
    DownloadRegistry &registry;
    FileCancellation activeTask;
    Request input;
    Result result;
    QString id, scope, path, position, local, cfi, progressRoute, editedAt;
    quint64 generation = 0, revision = 0;
    int bookId = 0;
    bool superseded = false;
    bool resumingRegistration = false, registrationNeedsReview = false;
    bool read = false, snapshotReady = false, changedChoice = false, finished = false;
    FileStamp stamp;
    PositionInfo localInfo;
    Fb2Snapshot fb;
    QJsonObject record, remote, outgoing;
};
