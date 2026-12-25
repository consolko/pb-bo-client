#include "session_credentials.h"
#include "file_work.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStorageInfo>
#include <utility>

namespace {
constexpr auto sessionPermissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
bool privateSessionPermissions(QFileDevice::Permissions permissions) {
    constexpr auto shared = QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup |
                            QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther | QFileDevice::ExeOwner;
    return (permissions & sessionPermissions) == sessionPermissions && !(permissions & shared);
}
bool permissionlessStorage(const QString &path) {
    const auto type = QStorageInfo(path).fileSystemType();
    return type == "vfat" || type == "msdos" || type == "exfat";
}
bool validRefresh(const QString &refresh) {
    static const QRegularExpression nativeRefresh("^[a-f0-9]{64}$");
    return nativeRefresh.match(refresh).hasMatch();
}

}

SessionCredentials::SessionCredentials(QString root) : rootDir(std::move(root)) {}

QString SessionCredentials::normalizeAddress(QString address) {
    address = address.trimmed();
    while (address.endsWith('/')) address.chop(1);
    return address;
}

bool SessionCredentials::validServer(const QUrl &url) {
#ifdef BOOKORBIT_TEST_HTTP
    const bool local = url.scheme() == "http" &&
        (url.host() == "localhost" || url.host() == "127.0.0.1" || url.host() == "host.containers.internal") && url.path().isEmpty();
#else
    const bool local = false;
#endif
    return url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty() &&
        !url.hasQuery() && !url.hasFragment() && (url.scheme() == "https" || local);
}

void SessionCredentials::selectConnection(const QUrl &server, const QString &username) {
    endpoint = server;
    user = username;
    token.clear(); refreshToken.clear(); sessionStored = false; sessionNotice.clear();
    const auto key = QCryptographicHash::hash((endpoint.toString()+"\n"+user).toUtf8(), QCryptographicHash::Sha256).toHex();
    scopeDir = rootDir + "/" + QString::fromLatin1(key.left(24));
}

void SessionCredentials::load() {
    QDir().mkpath(scopeDir);
    refreshToken.clear(); sessionStored = false; sessionNotice.clear();
    const QString path = scopeDir+"/session.json";
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink()) return;
    const bool protectedFile = info.isFile() && !info.isSymLink() &&
        info.canonicalPath() == info.absolutePath() &&
        (permissionlessStorage(scopeDir) || privateSessionPermissions(info.permissions()) ||
         (QFile::setPermissions(path, sessionPermissions) &&
          privateSessionPermissions(QFileInfo(path).permissions())));
    if (!protectedFile) {
        sessionNotice = QFile::remove(path) ? uiMessage("could_not_protect_the_saved_session_sign_in_again")
                                           : uiMessage("could_not_protect_or_remove_sign_in_data_check_device_storage");
        return;
    }
    const auto session = readObject(path);
    refreshToken = session["refreshToken"].toString();
    if (!validRefresh(refreshToken)) {
        refreshToken.clear();
        if (!QFile::remove(path)) sessionNotice = uiMessage("could_not_remove_old_sign_in_data");
    } else if (session.contains("password")) {
        if (!save()) refreshToken.clear();
    } else sessionStored = true;
}

bool SessionCredentials::acceptCredentials(const QJsonObject &response) {
    const QString access = response["accessToken"].toString();
    const QString refresh = response["refreshToken"].toString();
    if (access.isEmpty() || access.size() > 8192 || access.contains('\r') || access.contains('\n') ||
        !validRefresh(refresh)) return false;
    token = access.toUtf8(); refreshToken = refresh;
    save(); // A storage failure leaves this login usable until the application closes.
    return true;
}

bool SessionCredentials::save() {
    const QString path = scopeDir+"/session.json";
    QSaveFile file(path);
    const auto bytes = QJsonDocument(QJsonObject{{"refreshToken", refreshToken}}).toJson();
    const QFileInfo info(path);
    const bool permissionless = permissionlessStorage(scopeDir);
    sessionStored = !info.isSymLink() && QFileInfo(scopeDir).canonicalFilePath() == scopeDir &&
        file.open(QIODevice::WriteOnly) &&
        (permissionless || (file.setPermissions(sessionPermissions) && privateSessionPermissions(file.permissions()))) &&
        file.write(bytes) == bytes.size() && file.commit() &&
        (permissionless || privateSessionPermissions(QFileInfo(path).permissions()));
    if (!sessionStored) {
        file.cancelWriting();
        const bool removed = (!QFile::exists(path) && !QFileInfo(path).isSymLink()) || QFile::remove(path);
        sessionNotice = removed ? uiMessage("could_not_protect_the_saved_session_you_will_need_to_sign_in_aga_920b4e")
                                : uiMessage("could_not_protect_or_remove_sign_in_data_check_device_storage");
    } else sessionNotice.clear();
    return sessionStored;
}

void SessionCredentials::clearLocal() {
    token.clear(); refreshToken.clear(); sessionStored = false; sessionNotice.clear();
    const QString path = scopeDir+"/session.json";
    if ((QFile::exists(path) || QFileInfo(path).isSymLink()) && !QFile::remove(path))
        sessionNotice = uiMessage("could_not_remove_the_invalid_session_from_this_device");
}

bool SessionCredentials::logoutLocal() {
    const QString path = scopeDir+"/session.json";
    if (QFile::exists(path) && !QFile::remove(path)) {
        sessionNotice = uiMessage("could_not_remove_the_saved_session_check_device_storage");
        return false;
    }
    token.clear(); refreshToken.clear(); sessionStored = false; sessionNotice.clear();
    return true;
}
