#pragma once

#include "i18n.h"
#include <QByteArray>
#include <QUrl>

// Persistent credentials only. Request ownership, generations and UI signals
// remain with the caller.
class SessionCredentials {
public:
    explicit SessionCredentials(QString root);

    void selectConnection(const QUrl &server, const QString &username);
    void load();
    bool acceptCredentials(const QJsonObject &response);
    bool save();
    void clearLocal();
    // A failed removal preserves the active credentials, matching local logout.
    bool logoutLocal();

    static QString normalizeAddress(QString address);
    static bool validServer(const QUrl &url);

    QUrl endpoint;
    QString user;
    const QString rootDir;
    QString scopeDir;
    QByteArray token;
    QString refreshToken;
    bool sessionStored = false;
    UiMessage sessionNotice;
};
