#pragma once
#include "file_executor.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkReply>
#include <QPointer>
#include <QSet>
#include <atomic>
#include <functional>
#include <memory>

// Account-scoped thumbnail cache: cover-<bookId>.png files plus cover-index.json versions.
class CoverCache : public QObject {
    Q_OBJECT
public:
    using Get = std::function<QNetworkReply *(const QString &)>;
    CoverCache(FileExecutor &files, Get get);
    void setScope(const QString &directory);
    QString url(int bookId) const;
    int revision() const { return version; }
    void remove(int bookId);
    void cleanup(const QSet<int> &visible, const QSet<int> &downloaded);
    void fetch(const QJsonArray &items, bool allowNetworkPrompt = true);
    void stop();
#ifdef BOOKORBIT_TEST_HTTP
    std::shared_ptr<std::atomic<quint64>> decodes=std::make_shared<std::atomic<quint64>>(0);
#endif
signals:
    void changed();
    void drained();
    void networkUnavailable();
private:
#if defined(BOOKORBIT_TEST_HTTP) || defined(BOOKORBIT_CHECK_ACCESS)
    friend struct ClientWorkerCheck;
#endif
    void fetchNext();
    void saveIndex();
    QString path(int bookId) const;
    FileExecutor &files;
    Get get;
    QString scope;
    QJsonObject versions, revisions;
    QList<std::pair<int,QString>> queue;
    QPointer<QNetworkReply> active;
    FileCancellation task;
    int version=0, generation=0;
    bool indexDirty=false, allowNetworkPrompt=true;
};
