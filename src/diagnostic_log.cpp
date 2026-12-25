#include "diagnostic_log.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#include <QUrl>
#include <cstdio>

namespace {
constexpr qint64 rotationBytes = 128 * 1024;

bool failed(const QString &reason) {
    std::fprintf(stderr, "bookorbit diagnostic log: %s\n", qPrintable(reason));
    return false;
}

QJsonObject diagnosticFields(const QJsonObject &fields) {
    // Keep diagnostic metadata only. Never copy a response or credentials
    // wholesale, including when a caller adds fields to device/storage data.
    static const QSet<QString> allowed{
        "error", "http", "task", "reason", "stage", "detail", "state", "result",
        "executable", "data", "path", "destination", "permissions", "filesystem",
        "valid", "readonly", "freeBytes", "firmware", "usb", "battery", "charging",
        "connected", "candidate", "attempt", "installed", "installBlocker", "stagedBytes",
        "enabled", "startupDone", "last", "now", "redirectsLeft", "networkError",
        "manual", "tag", "archiveBytes", "progress", "sha256", "expectedSha256",
        "bytes", "expectedBytes", "canInstall", "busy", "retained", "blocked"
    };
    QJsonObject result;
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const auto key = it.key();
        const auto &value = it.value();
        if (key == "device" || key == "storage") {
            result[key] = diagnosticFields(value.toObject());
        } else if (key == "url" || key == "source") {
            const QUrl url(value.toString());
            result[key] = url.adjusted(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment)
                              .toString().left(512);
        } else if (allowed.contains(key) && !value.isObject() && !value.isArray()) {
            result[key] = value;
        }
    }
    return result;
}
}

DiagnosticLog::DiagnosticLog(const QString &root) : filePath(root + "/diagnostic.log") {
    clock.start();
}

bool DiagnosticLog::append(const QString &event, const QJsonObject &fields) {
    const QString previous = filePath + ".1";
    const QFileInfo current(filePath);
    if (current.isSymLink() || QFileInfo(previous).isSymLink())
        return failed("Unsafe log path");
    if (current.size() > rotationBytes) {
        if ((QFile::exists(previous) && !QFile::remove(previous)) || !QFile::rename(filePath, previous))
            return failed("Cannot rotate log");
    }
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) return failed(file.errorString());
    auto entry = diagnosticFields(fields);
    entry["event"] = event;
    entry["at"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    entry["pid"] = QCoreApplication::applicationPid();
    entry["version"] = QCoreApplication::applicationVersion();
    entry["seq"] = ++sequence;
    entry["elapsedMs"] = clock.elapsed();
    const auto line = QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
    if (file.write(line) != line.size() || !file.flush()) return failed(file.errorString());
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}
