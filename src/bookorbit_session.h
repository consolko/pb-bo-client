#pragma once

#include "session_credentials.h"
#include "reading_progress.h"
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QSslConfiguration>
#include <functional>
#include <vector>

// Transport and credentials only. Account/UI generations and replay decisions belong to Client.
class BookOrbitSession : public QObject {
public:
    enum class JsonShape { Object, Array };

    struct JsonResult {
        int httpStatus = 0;
        int mergedBookId = 0;
        QHash<int, ReadingProgress::Result> writes;
        QNetworkReply::NetworkError networkError = QNetworkReply::NoError;
        QJsonObject object;
        UiMessage message;
        bool cancelled = false;
        bool credentialsRejected = false;

        bool ok() const { return !cancelled && message.code.isEmpty(); }
    };

    using JsonCallback = std::function<void(const JsonResult &)>;
    using RefreshCallback = JsonCallback;

    BookOrbitSession(QUrl endpoint, QString root, QObject *parent = nullptr);
    ~BookOrbitSession() override;

    bool authenticated() const { return !credentials_.token.isEmpty(); }
    bool canRefresh() const { return !credentials_.refreshToken.isEmpty(); }
    QUrl endpointUrl() const { return credentials_.endpoint; }
    QString username() const { return credentials_.user; }
    QString scopeDir() const { return credentials_.scopeDir; }
    bool sessionStored() const { return credentials_.sessionStored; }
    UiMessage sessionNotice() const { return credentials_.sessionNotice; }
    quint64 revision() const { return revision_; }

    void selectConnection(const QUrl &endpoint, const QString &user);
    void loadSaved();
    bool acceptLogin(const QJsonObject &response);
    void clearCredentials();

    // Runs afterLocalLogout synchronously after successful local removal. Its return
    // value controls remote revocation. False local result leaves credentials intact.
    bool logout(const std::function<bool()> &afterLocalLogout, JsonCallback callback);

    // Returned replies are owned here and deleted after finished handlers have run.
    QNetworkReply *get(const QString &path, int deadlineMs = 0);
    QNetworkReply *jsonRequest(const QString &path, const QJsonObject &payload, bool get,
                              JsonShape shape, JsonCallback callback);

    using SupportCallback = std::function<void(UiMessage)>;
    void checkProgressSupport(SupportCallback callback);
    UiMessage progressWarning() const { return supportError; }
    // Callers must first persist each outgoing intent. An incomplete result never authorizes a replay.
    void writeProgress(const QList<ReadingProgress::Write> &writes, JsonCallback callback);

    // All callers join the same refresh. Cancellation detaches callbacks before aborting.
    void refresh(RefreshCallback callback);
    void cancelRefresh();
    bool refreshing() const { return !activeRefresh.isNull(); }

    std::function<void(const QString &, int, int)> requestFinished;

private:
#if defined(BOOKORBIT_TEST_HTTP) || defined(BOOKORBIT_CHECK_ACCESS)
    friend struct ClientWorkerCheck;
#endif
    enum class Method { Get, Post, Put };
    void resetSupport();
    QNetworkReply *jsonRequest(const QString &path, const QJsonObject &payload, Method method,
                               JsonShape shape, JsonCallback callback);
    using RawCallback = std::function<void(QNetworkReply *, const QByteArray &)>;

    QNetworkReply *refreshReply() const { return activeRefresh.data(); }
    QNetworkRequest request(const QString &path) const;
    QNetworkReply *sendJsonRequest(const QString &path, const QJsonObject &payload, Method method,
                                  RawCallback callback);
    UiMessage requestError(const QNetworkReply &reply, int code) const;
    void deadline(QNetworkReply *reply, int milliseconds);

    QNetworkAccessManager network;
    SessionCredentials credentials_;
    quint64 revision_ = 0;
    quint64 supportGeneration = 0;
    bool supportKnown = false;
    UiMessage supportError;
    std::vector<SupportCallback> supportWaiters;
    mutable QString sslHost;
    mutable QSslConfiguration ssl;
    QPointer<QNetworkReply> activeRefresh;
    quint64 refreshGeneration = 0;
    std::vector<RefreshCallback> refreshWaiters;
};
