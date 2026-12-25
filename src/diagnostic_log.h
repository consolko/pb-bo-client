#pragma once

#include <QElapsedTimer>
#include <QJsonObject>

class DiagnosticLog {
public:
    explicit DiagnosticLog(const QString &root);
    const QString &path() const { return filePath; }
    bool append(const QString &event, const QJsonObject &fields);

private:
    const QString filePath;
    QElapsedTimer clock;
    qint64 sequence = 0;
};
