#include "bookorbit_session.h"
#include "file_work.h"
#include <QJsonDocument>
#include <QSslCertificate>
#include <QTimer>
#include <cstring>
#include <memory>
#include <utility>

namespace {
// QNAM may resend seekable POST or PUT bodies after losing the response. A consumed
// sequential body cannot be reset, so an uncertain write remains uncertain.
class JsonUpload final : public QIODevice {
public:
    explicit JsonUpload(QByteArray data) : bytes(std::move(data)) {
        open(QIODevice::ReadOnly);
    }

    bool isSequential() const override { return true; }
    bool reset() override { return false; }
    qint64 size() const override { return bytes.size(); }
    qint64 bytesAvailable() const override {
        return bytes.size() - offset + QIODevice::bytesAvailable();
    }
    bool atEnd() const override { return offset == bytes.size(); }

protected:
    qint64 readData(char *data, qint64 limit) override {
        const auto count = qMin(limit, qint64(bytes.size() - offset));
        if (count > 0) {
            std::memcpy(data, bytes.constData() + offset, size_t(count));
            offset += count;
        }
        return count;
    }

    qint64 writeData(const char *, qint64) override { return -1; }

private:
    QByteArray bytes;
    qint64 offset = 0;
};
}

BookOrbitSession::BookOrbitSession(QUrl server, QString root, QObject *parent)
    : QObject(parent), credentials_(std::move(root)) {
    credentials_.selectConnection(server, {});
    network.setTransferTimeout(15000);
}

BookOrbitSession::~BookOrbitSession() {
    // Client members may already be gone. Disable both JSON callbacks/logging and
    // external stream consumers before abort can synchronously emit finished.
    requestFinished = {};
    refreshWaiters.clear();
    ++refreshGeneration;
    activeRefresh.clear();
    const auto replies = network.findChildren<QNetworkReply *>();
    for (auto *reply : replies) QObject::disconnect(reply, nullptr, nullptr, nullptr);
    for (auto *reply : replies) {
        if (!reply->isFinished()) reply->abort();
    }
}

void BookOrbitSession::selectConnection(const QUrl &server, const QString &user) {
    cancelRefresh();
    resetSupport();
    sslHost.clear();
    credentials_.selectConnection(server, user);
    ++revision_;
}

QNetworkRequest BookOrbitSession::request(const QString &path) const {
    const auto &endpoint = credentials_.endpoint;
    QNetworkRequest result(QUrl(endpoint.toString() + path));
    if (endpoint.scheme() == "https") {
        if (sslHost != endpoint.host()) {
            ssl = result.sslConfiguration();
            auto certificates = ssl.caCertificates();
            if (endpoint.host() == "books.lan") {
                certificates.append(QSslCertificate::fromPath(
                    ":/books-lan-ca.pem", QSsl::Pem, QSslCertificate::PatternSyntax::FixedString));
            }
            certificates.append(QSslCertificate::fromPath(
                credentials_.rootDir + "/certificates/" + endpoint.host() + ".pem",
                QSsl::Pem, QSslCertificate::PatternSyntax::FixedString));
            ssl.setCaCertificates(certificates);
            sslHost = endpoint.host();
        }
        result.setSslConfiguration(ssl);
    }
    result.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    if (!credentials_.token.isEmpty()) result.setRawHeader("Authorization", "Bearer " + credentials_.token);
    return result;
}

void BookOrbitSession::deadline(QNetworkReply *reply, int milliseconds) {
    if (milliseconds > 0) {
        QTimer::singleShot(milliseconds, reply, [reply] {
            if (!reply->isFinished()) reply->abort();
        });
    }
}

QNetworkReply *BookOrbitSession::get(const QString &path, int deadlineMs) {
    auto *reply = network.get(request(path));
    deadline(reply, deadlineMs);
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    return reply;
}

QNetworkReply *BookOrbitSession::sendJsonRequest(const QString &path, const QJsonObject &payload,
                                                Method method, RawCallback callback) {
    auto req = request(path);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    QNetworkReply *reply;
    if (method == Method::Get) {
        reply = network.get(req);
    } else {
        auto *upload = new JsonUpload(QJsonDocument(payload).toJson(QJsonDocument::Compact));
        req.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
        req.setHeader(QNetworkRequest::ContentLengthHeader, upload->size());
        reply = method == Method::Put ? network.put(req, upload) : network.post(req, upload);
        upload->setParent(reply);
    }
    auto bytes = std::make_shared<QByteArray>();
    connect(reply, &QNetworkReply::readyRead, this, [reply, bytes] {
        // Never retain an unbounded response, even if one packet exceeds the limit.
        bytes->append(reply->read(maxJson + 1 - bytes->size()));
        if (bytes->size() > maxJson) reply->abort();
    });
    deadline(reply, 20000);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, bytes, callback = std::move(callback), path] {
        reply->deleteLater();
        // abort() also emits finished, but the reply is already closed.
        if (reply->isReadable() && bytes->size() <= maxJson)
            bytes->append(reply->read(maxJson + 1 - bytes->size()));
        if (requestFinished) {
            requestFinished(path.section('?', 0, 0), int(reply->error()),
                            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt());
        }
        callback(reply, *bytes);
    });
    return reply;
}

UiMessage BookOrbitSession::requestError(const QNetworkReply &reply, int code) const {
    switch (reply.error()) {
    case QNetworkReply::SslHandshakeFailedError:
        return uiMessage("could_not_verify_the_server_tls_certificate_check_the_trusted_ca_3413a3");
    case QNetworkReply::HostNotFoundError:
        return uiMessage("server_not_found_1_check_wi_fi_and_dns").arg(credentials_.endpoint.host());
    case QNetworkReply::ConnectionRefusedError:
        return uiMessage("the_server_refused_the_connection_check_the_address_and_network");
    case QNetworkReply::TimeoutError:
    case QNetworkReply::OperationCanceledError:
        return uiMessage("connection_timed_out_check_the_network_and_try_again");
    default:
        break;
    }
    if (code == 401) return uiMessage("not_signed_in_or_session_expired_sign_in_again");
    if (code >= 400) return uiMessage("server_http_error").arg(code);
    return uiMessage("the_server_is_unavailable_downloaded_books_can_be_read_offline");
}

QNetworkReply *BookOrbitSession::jsonRequest(const QString &path, const QJsonObject &payload,
                                            bool get, JsonShape shape, JsonCallback callback) {
    return jsonRequest(path, payload, get ? Method::Get : Method::Post, shape, std::move(callback));
}

QNetworkReply *BookOrbitSession::jsonRequest(const QString &path, const QJsonObject &payload,
                                            Method method, JsonShape shape, JsonCallback callback) {
    return sendJsonRequest(path, payload, method,
                          [this, shape, callback = std::move(callback)](QNetworkReply *reply, const QByteArray &bytes) {
        JsonResult result;
        result.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.networkError = reply->error();
        if (result.networkError != QNetworkReply::NoError || result.httpStatus < 200 ||
            result.httpStatus >= 300 || bytes.size() > maxJson) {
            result.message = requestError(*reply, result.httpStatus);
            if (result.httpStatus == 404 && bytes.size() <= maxJson) {
                const auto error = QJsonDocument::fromJson(bytes).object();
                if (error["errorCode"] == "BOOK_MERGED")
                    result.mergedBookId = error["errorMeta"].toObject()["targetBookId"].toInt();
            }
        } else {
            QJsonParseError error;
            const auto doc = QJsonDocument::fromJson(bytes, &error);
            if (error.error != QJsonParseError::NoError ||
                (shape == JsonShape::Array ? !doc.isArray() : !doc.isObject())) {
                result.message = uiMessage("the_server_returned_invalid_data");
            } else {
                result.object = shape == JsonShape::Array ? QJsonObject{{"items", doc.array()}} : doc.object();
            }
        }
        callback(result);
    });
}

void BookOrbitSession::resetSupport() {
    ++supportGeneration;
    supportKnown = false;
    supportError.clear();
    supportWaiters.clear();
}

void BookOrbitSession::checkProgressSupport(SupportCallback callback) {
    if (supportKnown) {
        callback(supportError);
        return;
    }
    supportWaiters.push_back(std::move(callback));
    if (supportWaiters.size() > 1) return;
    jsonRequest("/api/v1/app-info", {}, Method::Get, JsonShape::Object,
        [this, generation = supportGeneration](const JsonResult &result) {
            if (generation != supportGeneration) return;
            const auto error = result.ok() ? ReadingProgress::compatibilityError(result.object)
                                           : uiMessage("server_info_unavailable");
            supportError = error;
            supportKnown = error.code != "server_info_unavailable";
            auto waiters = std::exchange(supportWaiters, {});
            for (auto &waiter : waiters) {
                if (generation != supportGeneration) break;
                waiter(error);
            }
        });
}

void BookOrbitSession::writeProgress(const QList<ReadingProgress::Write> &writes, JsonCallback callback) {
    const auto body = ReadingProgress::payload(writes);
    if (!supportKnown || !supportError.isEmpty() || !body) {
        JsonResult failure;
        failure.message = !supportKnown ? uiMessage("server_info_unavailable")
                         : !supportError.isEmpty() ? supportError : uiMessage("the_server_returned_invalid_data");
        callback(failure);
        return;
    }
    jsonRequest("/api/v1/reading-progress", *body, Method::Put, JsonShape::Object,
        [writes, callback = std::move(callback)](JsonResult result) {
            result.writes = ReadingProgress::results(result.object, writes);
            callback(result);
        });
}

void BookOrbitSession::cancelRefresh() {
    ++refreshGeneration;
    auto reply = activeRefresh;
    activeRefresh.clear();
    // Client discards resumptions when its context is invalidated.
    refreshWaiters.clear();
    if (reply) reply->abort();
}

void BookOrbitSession::refresh(RefreshCallback callback) {
    refreshWaiters.push_back(std::move(callback));
    if (activeRefresh) return;
    const auto generation = ++refreshGeneration;
    const auto credential = credentials_.refreshToken;
    const auto server = credentials_.endpoint;
    activeRefresh = jsonRequest("/api/v1/auth/refresh", {{"refreshToken", credential}}, false, JsonShape::Object,
                               [this, generation, credential, server](const JsonResult &response) {
        if (generation != refreshGeneration) return;
        activeRefresh.clear();
        auto waiters = std::exchange(refreshWaiters, {});
        JsonResult result = response;
        if (server != credentials_.endpoint || credential != credentials_.refreshToken) {
            result.cancelled = true;
        } else if (result.ok()) {
            if (!credentials_.acceptCredentials(result.object)) {
                resetSupport();
                credentials_.clearLocal();
                result.credentialsRejected = true;
                result.message = uiMessage("the_server_response_contains_no_valid_session");
            }
            ++revision_;
        } else if (result.httpStatus == 401) {
            resetSupport();
            credentials_.clearLocal();
            result.credentialsRejected = true;
            ++revision_;
        }
        // Refresh callers need only the outcome, never the rotated tokens.
        result.object = {};
        for (auto &waiter : waiters) {
            if (waiter) waiter(result);
        }
    });
}

void BookOrbitSession::loadSaved() {
    cancelRefresh();
    resetSupport();
    credentials_.load();
    ++revision_;
}

bool BookOrbitSession::acceptLogin(const QJsonObject &response) {
    cancelRefresh();
    resetSupport();
    if (!credentials_.acceptCredentials(response)) {
        clearCredentials();
        return false;
    }
    ++revision_;
    return true;
}

void BookOrbitSession::clearCredentials() {
    cancelRefresh();
    resetSupport();
    credentials_.clearLocal();
    ++revision_;
}

bool BookOrbitSession::logout(const std::function<bool()> &afterLocalLogout, JsonCallback callback) {
    const auto credential = credentials_.refreshToken;
    cancelRefresh();
    if (!credentials_.logoutLocal()) return false;
    resetSupport();
    const auto logoutRevision = ++revision_;
    const bool send = afterLocalLogout();
    if (revision_ != logoutRevision) return true;
    if (credential.isEmpty()) {
        callback({});
    } else if (send) {
        jsonRequest("/api/v1/auth/logout", {{"refreshToken", credential}}, false, JsonShape::Object, std::move(callback));
    }
    return true;
}
