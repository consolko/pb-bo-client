#pragma once

#include "file_work.h"
#include "i18n.h"
#include <QJsonObject>
#include <QPointer>
#include <functional>

class BookOrbitSession;
class DownloadRegistry;
class QNetworkReply;

// Resolve one BOOK_MERGED response. Other editions keep their original
// owner until their own membership and contents have been verified.
class BookMergeJob : public QObject {
public:
    struct Result {
        QJsonObject book;
        UiMessage error;
        bool unauthorized = false;
        bool ok() const { return error.isEmpty() && !book.isEmpty(); }
    };
    BookMergeJob(BookOrbitSession &session, FileExecutor &executor, DownloadRegistry &registry, QObject *parent);
    ~BookMergeJob() override;
    void start(int source, int target, int fileId);
    std::function<bool()> current;
    std::function<void(Result)> completed;
private:
    bool acceptContext();
    void checkBook(const QJsonObject &response);
    void mismatch();
    void rebind();
    void finish(UiMessage error = {}, bool unauthorized = false);

    BookOrbitSession &session;
    FileExecutor &files;
    DownloadRegistry &registry;
    QPointer<QNetworkReply> reply;
    QString id, scope, profile, path;
    quint64 generation = 0, revision = 0;
    int targetId = 0;
    FileStamp localStamp, registryStamp;
    QJsonObject previous, book;
    bool finished = false;
};
