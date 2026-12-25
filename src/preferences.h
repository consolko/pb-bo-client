#pragma once

#include <QJsonObject>

struct UiMessage;

// One snapshot of the shared preferences. Client decides when a change takes
// effect, especially when diagnostic logging is enabled only for this run.
class AppPreferences {
public:
    explicit AppPreferences(const QString &root);

    static bool validLanguage(const QString &language);
    static bool validLocalSort(const QString &sort);
    QString language() const;
    QString localSort() const;
    QString downloadDirectory() const;
    bool diagnosticLogging() const;

    bool saveLanguage(const QString &language);
    bool saveLocalSort(const QString &sort);
    bool saveDownloadDirectory(const QString &directory, UiMessage *error);
    bool saveDiagnosticLogging(bool enabled, UiMessage *error);

private:
    bool save(const QString &key, const QJsonValue &value, UiMessage *error = nullptr);
    const QString path;
    QJsonObject values;
};
