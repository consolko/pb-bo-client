#pragma once

#include "book_file.h"
#include "bookorbit_session.h"
#include "file_executor.h"
#include "file_work.h"
#include "i18n.h"
#include <QCryptographicHash>
#include <QPointer>
#include <functional>
#include <memory>

class DownloadRegistry;

// One job owns a single user action, including at most one authentication retry.
class DownloadJob : public QObject {
public:
    enum class Phase { Preparing, Metadata, Refreshing, Receiving, Checking, Staging, Moving, Committing, Finished };
    enum class Mode { Normal, ReplacePdfBackup, SeparateEdition };
    struct Result {
        QJsonObject book;
        QString path;
        UiMessage message;
        bool success = false;
        bool cancelled = false;
        bool first = false;
        bool unchanged = false;
        bool unauthorized = false;
    };

    DownloadJob(BookOrbitSession &session, FileExecutor &executor, DownloadRegistry &registry, QObject *parent = nullptr);
    ~DownloadJob() override;
    void start(QJsonObject book, QString directory, bool renew, bool refetch, Mode action = Mode::Normal);
    void cancel();
    Phase phase() const { return state; }
    bool cancellable() const { return state != Phase::Committing && state != Phase::Finished; }
    bool receiving() const { return state == Phase::Receiving && reply && !reply->isFinished(); }
    FileCancellation task() const { return activeTask; }

    std::function<bool()> current;
    std::function<void(Phase, UiMessage)> changed;
    std::function<void(Result)> completed;
    std::function<void(QString, QJsonObject)> diagnostic;
    std::function<void(bool)> refreshed;

private:
    bool enter(Phase phase, UiMessage message);
    bool validContext() const;
    bool acceptContext();
    bool readerClosed() const;
    bool checkNetwork();
    void fetchMetadata();
    void acceptMetadata(const BookOrbitSession::JsonResult &result);
    void refresh();
    void receive();
    void readBody();
    void bodyFinished();
    void checkPrevious();
    void previousChecked(const QByteArray &digest, bool backupIntact);
    void stage();
    void promote(const FileStamp &stamp, const FileStamp &journalStamp);
    void commit(const FileStamp &stamp);
    void stopPending();
    void finish(UiMessage message, bool success = false);

    BookOrbitSession &session;
    FileExecutor &files;
    DownloadRegistry &registry;
    Phase state = Phase::Preparing;
    Mode mode = Mode::Normal;
    int mergeTarget = 0;
    bool fetchingTarget = false;
    Result result;
    Edition edition;
    QJsonObject previous, record;
    quint64 generation = 0, revision = 0;
    QString scope, profile, id, directory, oldFile, staging, finalPath, journal, recordPath;
    FileStamp oldStamp, registryStamp;
    bool allowRefresh = false, checkMetadata = false;
    QPointer<QNetworkReply> reply;
    FileCancellation activeTask;
    std::shared_ptr<QSaveFile> output;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    qint64 bytes = 0;
};
