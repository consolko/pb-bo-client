#pragma once

#include "file_work.h"
#include "i18n.h"
#include <QCryptographicHash>
#include <QPointer>
#include <functional>

class BookOrbitSession;
class DownloadRegistry;
class QNetworkReply;

// Compares one local edition with its full server download. The caller owns the queue.
class LibraryVerificationJob : public QObject {
public:
    enum class Outcome { Match, Different, Error, Cancelled };
    enum class Purpose { VerifyLibrary, CompareOnly };
    struct Result {
        Outcome outcome = Outcome::Error;
        UiMessage message;
        bool unauthorized = false;
        bool fileCurrent = true;
        qint64 bytes = 0;
    };

    LibraryVerificationJob(BookOrbitSession &session, FileExecutor &executor, DownloadRegistry &registry,
                           QObject *parent = nullptr);
    ~LibraryVerificationJob() override;
    void start(QString id, Purpose purpose = Purpose::VerifyLibrary);
    void cancel();
    FileCancellation task() const { return activeTask; }

    std::function<bool()> current;
    std::function<void(UiMessage)> changed;
    std::function<void(bool)> refreshed;
    std::function<void(QString, int, int)> logEvent;
    std::function<void(Result)> completed;

private:
    enum class Phase { Idle, Checking, Receiving, Refreshing, Rechecking, Finished };
    bool acceptContext();
    bool checkNetwork();
    void checkLocal();
    void receive();
    void readBody();
    void bodyFinished();
    void refresh();
    void saveResult();
    void stopPending();
    void finish(UiMessage message, Outcome outcome = Outcome::Error);

    BookOrbitSession &session;
    FileExecutor &files;
    DownloadRegistry &registry;
    Phase state = Phase::Idle;
    Purpose purpose = Purpose::VerifyLibrary;
    Result result;
    QString id, scope, profile, path;
    quint64 generation = 0, revision = 0;
    FileStamp localStamp, registryStamp;
    FileCancellation activeTask;
    QPointer<QNetworkReply> reply;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    bool allowRefresh = true;
};
