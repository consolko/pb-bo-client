#pragma once

#include "client.h"
#include <QEventLoop>
#include <QTimer>
#include <functional>

struct ClientWorkerCheck {
    static QString uiContext(const Client &client) { return client.uiContext; }
    static FileExecutor &executor(Client &client) { return client.files; }
    static DownloadRegistry &registry(Client &client) { return client.registry; }
    static bool recentsIdle(const Client &client) { return !client.registry.loading() && !client.recentsScheduled && !client.recentsRequested; }
    static void changeAccount(Client &client) { client.registry.invalidateAccount(); }
    static bool receiving(const Client &client) { return client.downloadJob && client.downloadJob->receiving(); }
    static QPointer<QNetworkReply> sessionRestoreReply(const Client &client) { return client.session.refreshReply(); }
    static QNetworkRequest sessionRequest(const Client &client, const QString &path) { return client.session.request(path); }
    static QPointer<QNetworkReply> coverReply(const Client &client) { return client.covers.active; }
    static bool coverPending(const Client &client) { return bool(client.covers.task); }
    static bool coversIdle(const Client &client) { return client.covers.queue.isEmpty() && !client.covers.active && !client.covers.task; }
    static void stopCovers(Client &client) { client.covers.stop(); }
    static FileCancellation task(const Client &client) {
        if (client.downloadJob) return client.downloadJob->task();
        if (client.progressJob) return client.progressJob->task();
        if (client.verificationJob) return client.verificationJob->task();
        return client.fileTask;
    }
    static bool cleanupRunning(const Client &client) { return client.registry.cleanup().running(); }
    static bool cleanupCancelled(const Client &client) { return client.registry.cleanup().cancelled(); }
    static quint64 cleanupId(const Client &client) { return client.registry.cleanup().generation(); }
    static QString scope(const Client &client) { return client.registry.scope(); }
    static void cancelCleanup(Client &client) { client.registry.cleanup().cancel(); }
    static void cleanup(Client &client) { client.registry.cleanup().run(); }
    static void invalidateSession(Client &client) { client.invalidateSession(); }
    static void reload(Client &client) { client.loadRecords(); }
    static QJsonObject record(const Client &client,const QString &id) { return client.registry.record(id); }
    static bool save(Client &client,const QString &id,const QJsonObject &record) { return client.registry.saveRecord(id,record); }
    static void store(Client &client,const QString &id,const QJsonObject &record) { client.registry.storeRecord(id,record); }
    static QStringList bookFiles(const Client &client,int bookId) { return client.registry.index().value(bookId); }
    static void publish(Client &client) { client.publishDataChanges(); }
    static void rebuild(Client &client) { client.invalidateLibrary(); client.invalidateSync(); }
    static void saveSyncMessage(Client &client,const QString &id,const UiMessage &message) {
        ProgressSyncJob::Result result;
        result.message = message;
        result.profile = readerProfile();
        result.saveStatus(client.registry, id);
        client.finishSync(id, ProgressSyncJob::Origin::User, std::move(result));
    }
    static void memoryMessages(Client &client,const UiMessage &message) {
        client.message=message; client.catalog.notice=message; client.session.credentials_.sessionNotice=message;
        client.logError=message; client.feedbackContext="settings"; client.feedbackResult="error";
        client.feedbackHidden=false; client.retranslate();
    }
    static bool maintenanceIdle(const Client &client) { return !client.registry.cleanup().running() && !client.registry.cleanup().pending(); }
};

inline bool waitUntil(const std::function<bool()> &predicate,int timeout=10000) {
    QEventLoop loop; QTimer poll;
    QObject::connect(&poll,&QTimer::timeout,&loop,[&] { if (predicate()) loop.quit(); });
    poll.start(5); QTimer::singleShot(timeout,&loop,&QEventLoop::quit);
    if (!predicate()) loop.exec();
    return predicate();
}
inline bool waitForLibrary(Client &client) {
    return waitUntil([&] { return !client.libraryLoading(); });
}
inline bool waitForRecents(Client &client) {
    return waitUntil([&] { return ClientWorkerCheck::recentsIdle(client); });
}
inline bool waitForMaintenance(Client &client) {
    return waitUntil([&] { return ClientWorkerCheck::maintenanceIdle(client); });
}

inline bool waitForClient(Client &client, const std::function<void()> &action, bool *completed = nullptr) {
    if (!waitForLibrary(client)) return false;
    QEventLoop loop;
    bool done = false, ok = false;
    auto connection = QObject::connect(&client, &Client::completed, &loop, [&](const QString &operation, bool success) {
        if (operation == "settings") return;
        done = true; ok = success; if (!client.busy()) loop.quit();
    });
    auto operation=QObject::connect(&client,&Client::operationChanged,&loop,[&] { if (done && !client.busy()) loop.quit(); });
    QTimer::singleShot(0, &loop, action);
    QTimer::singleShot(25000, &loop, &QEventLoop::quit);
    loop.exec();
    QObject::disconnect(connection); QObject::disconnect(operation);
    if (completed) *completed = done;
    return done && ok;
}
