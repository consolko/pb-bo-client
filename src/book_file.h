#pragma once
#include <QJsonObject>
#include <optional>

struct UiMessage;

struct FileId {
    int value = 0;
    static FileId fromJson(const QJsonValue &value);
};

enum class DownloadReason { Allowed, NoFile, UnknownFormat, InvalidMetadata, TooLarge, UnavailableDirectory };
constexpr qint64 maxBook = 100 * 1024 * 1024;

struct Edition {
    FileId id;
    QString format;
    QString role;
    std::optional<qint64> declaredBytes;
    DownloadReason downloadReason = DownloadReason::NoFile;

    static Edition fromJson(const QJsonObject &file);
    bool contentRole() const { return role == "primary" || role == "content"; }
    bool canDownload() const { return downloadReason == DownloadReason::Allowed; }
    bool readable(const QString &localFormat) const;
    bool supportsPosition() const;
    bool canSync(const QString &localFormat) const;
    bool matchesReceivedBytes(qint64 received) const;
};

int libraryBookId(const QJsonObject &record);
QJsonArray bookFiles(const QJsonObject &book);
QJsonObject uniqueBookFile(const QJsonObject &book, FileId id);
QJsonObject recordedEdition(const QJsonObject &record);
QJsonObject recordedBook(const QJsonObject &record);
QString fileFormat(const QJsonObject &file);
bool readableFormat(const QString &format);
UiMessage downloadMessage(DownloadReason reason);
