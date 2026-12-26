#include "book_file.h"
#include "file_work.h"
#include "i18n.h"
#include "progress.h"
#include <QSet>
#include <QJsonArray>
#include <cmath>

int libraryBookId(const QJsonObject &record) {
    const auto id = record["book"].toObject().value("id");
    return positiveId(id) ? id.toInt() : record["bookId"].toInt();
}

QJsonArray bookFiles(const QJsonObject &book) {
    QJsonArray result;
    QSet<int> seen;
    for (const auto value : book["files"].toArray()) {
        const auto file = value.toObject();
        const auto edition = Edition::fromJson(file);
        if (edition.id.value && !seen.contains(edition.id.value) && !edition.format.isEmpty() && edition.contentRole()) {
            result.append(file); seen.insert(edition.id.value);
        }
    }
    return result;
}

// Unlike the catalog projection, a write or rebind must reject duplicate IDs
// even if one of the duplicates would be filtered out by format or role.
QJsonObject uniqueBookFile(const QJsonObject &book, FileId id) {
    if (id.value <= 0) return {};
    QJsonObject selected;
    for (const auto value : book.value("files").toArray()) {
        const auto candidate = value.toObject();
        if (FileId::fromJson(candidate.value("id")).value != id.value) continue;
        if (!selected.isEmpty()) return {};
        selected = candidate;
    }
    return selected;
}

FileId FileId::fromJson(const QJsonValue &value) {
    return {positiveId(value) ? value.toInt() : 0};
}

QJsonObject recordedEdition(const QJsonObject &record) {
    const auto id = record.value("fileId");
    const auto book = record.value("book").toObject();
    auto file = book.value("selectedFile").toObject();
    if (file.value("id") != id) {
        file = {};
        for (const auto entry : book.value("files").toArray()) {
            const auto candidate = entry.toObject();
            if (candidate.value("id") == id) { file = candidate; break; }
        }
    }
    file["id"] = id;
    file["format"] = record.value("format").toString("epub");
    file["role"] = "content";
    if (!file.contains("sizeBytes")) file["sizeBytes"] = record.value("bytes");
    return file;
}

// v1 records can lack the catalog entirely. This local projection is never
// evidence that the file still belongs to this book on the server.
QJsonObject recordedBook(const QJsonObject &record) {
    auto book = record.value("book").toObject();
    book["id"] = libraryBookId(record);
    if (book.value("title").toString().isEmpty())
        book["title"] = QCoreApplication::translate("BookOrbit", "Book · file ") + QString::number(record.value("fileId").toInt());
    const auto selected = recordedEdition(record);
    book["selectedFile"] = selected;
    if (book.value("files").toArray().isEmpty()) book["files"] = QJsonArray{selected};
    return book;
}

QString fileFormat(const QJsonObject &file) {
    const auto format = file.value("format").toString().trimmed().toLower();
    static const QSet<QString> formats{"epub", "kepub", "fb2", "pdf", "djvu", "mobi", "azw", "azw3", "txt", "rtf",
        "doc", "docx", "html", "htm", "chm", "cbz", "cbr", "cb7", "cbx", "m4b", "mp3", "m4a", "opus", "ogg", "flac"};
    return formats.contains(format) ? format : QString{};
}

bool readableFormat(const QString &format) {
    static const QSet<QString> formats{"epub", "fb2", "pdf", "txt", "djvu"};
    return formats.contains(format);
}

Edition Edition::fromJson(const QJsonObject &file) {
    Edition edition;
    edition.id = FileId::fromJson(file.value("id"));
    edition.format = fileFormat(file);
    edition.role = file.value("role").toString();
    if (file.isEmpty() || !edition.contentRole()) return edition;
    if (!edition.id.value) {
        edition.downloadReason = DownloadReason::InvalidMetadata;
    } else if (edition.format.isEmpty()) {
        edition.downloadReason = DownloadReason::UnknownFormat;
    } else {
        const auto size = file.value("sizeBytes");
        const double bytes = size.toDouble(-1);
        if (size.isUndefined() || size.isNull()) {
            edition.downloadReason = DownloadReason::Allowed;
        } else if (!std::isfinite(bytes) || bytes < 0 || std::trunc(bytes) != bytes) {
            edition.downloadReason = DownloadReason::InvalidMetadata;
        } else if (bytes > maxBook) {
            edition.downloadReason = DownloadReason::TooLarge;
        } else {
            edition.declaredBytes = static_cast<qint64>(bytes);
            edition.downloadReason = DownloadReason::Allowed;
        }
    }
    return edition;
}

bool Edition::readable(const QString &localFormat) const {
    return readableFormat(localFormat.isEmpty() ? format : localFormat);
}

bool Edition::supportsPosition() const {
    return syncFormat(format);
}

bool Edition::canSync(const QString &localFormat) const {
    return localFormat == format && supportsPosition();
}

bool Edition::matchesReceivedBytes(qint64 received) const {
    return canDownload() && received > 0 && received <= maxBook && (!declaredBytes || received == *declaredBytes);
}

UiMessage downloadMessage(DownloadReason reason) {
    switch (reason) {
    case DownloadReason::Allowed: return {};
    case DownloadReason::NoFile: return uiMessage("no_content_file");
    case DownloadReason::UnknownFormat: return uiMessage("unknown_download_format");
    case DownloadReason::InvalidMetadata: return uiMessage("invalid_file_metadata");
    case DownloadReason::TooLarge: return uiMessage("file_exceeds_download_limit");
    case DownloadReason::UnavailableDirectory: return uiMessage("the_download_folder_is_unavailable_choose_another_folder_in_settings");
    }
    return {};
}
