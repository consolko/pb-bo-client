#include "preferences.h"
#include "file_work.h"
#include "i18n.h"

AppPreferences::AppPreferences(const QString &root)
    : path(root + "/preferences.json"), values(readObject(path)) {}

bool AppPreferences::validLanguage(const QString &language) {
    return language == "system" || interfaceLanguages().contains(language);
}

bool AppPreferences::validLocalSort(const QString &sort) {
    return sort == "recent" || sort == "title" || sort == "author";
}

QString AppPreferences::language() const {
    const auto value = values["language"].toString();
    return validLanguage(value) ? value : QStringLiteral("system");
}

QString AppPreferences::localSort() const {
    const auto value = values["localSort"].toString();
    return validLocalSort(value) ? value : QStringLiteral("recent");
}

QString AppPreferences::downloadDirectory() const {
    return values["downloadDirectory"].toString();
}

bool AppPreferences::diagnosticLogging() const {
    return values["diagnosticLogging"].toBool();
}

bool AppPreferences::save(const QString &key, const QJsonValue &value, UiMessage *error) {
    // Patch just this key. Preserve unknown fields and never persist a temporary
    // in-memory override as a side effect of saving another setting.
    auto next = values;
    next.insert(key, value);
    if (!writeObject(path, next, error)) return false;
    values.swap(next);
    return true;
}

bool AppPreferences::saveLanguage(const QString &language) {
    return validLanguage(language) && save("language", language);
}

bool AppPreferences::saveLocalSort(const QString &sort) {
    return validLocalSort(sort) && save("localSort", sort);
}

bool AppPreferences::saveDownloadDirectory(const QString &directory, UiMessage *error) {
    return save("downloadDirectory", directory, error);
}

bool AppPreferences::saveDiagnosticLogging(bool enabled, UiMessage *error) {
    return save("diagnosticLogging", enabled, error);
}
