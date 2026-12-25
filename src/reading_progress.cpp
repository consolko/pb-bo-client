#include "reading_progress.h"
#include "sync_decision.h"

#include <QDateTime>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QVersionNumber>
#include <algorithm>
#include <cmath>

namespace ReadingProgress {
namespace {

constexpr int maxWrites = 25;
constexpr int maxCfiLength = 2000;

bool percentage(const QJsonValue &value) {
    return value.isDouble() && value.toDouble() >= 0 && value.toDouble() <= 100;
}

bool nonNegative(const QJsonValue &value) {
    return value.isDouble() && std::isfinite(value.toDouble()) && value.toDouble() >= 0;
}

bool index(const QJsonValue &value) { return value.toInt(-1) >= 0; }
bool string(const QJsonValue &value) { return value.isString(); }

// Reject a timestamp without a zone, which Qt would interpret using the reader's clock.
QString utc(const QString &value) {
    static const QRegularExpression format(
        R"(\A[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,3})?(?:Z|[+-][0-9]{2}:[0-9]{2})\z)");
    if (!format.match(value).hasMatch()) return {};
    return QDateTime::fromString(value, Qt::ISODateWithMs).toUTC().toString(Qt::ISODateWithMs);
}

bool timestamp(const QJsonValue &value) { return !utc(value.toString()).isEmpty(); }

// Every 3.13 key must be present. Only explicit nulls omit an extra coordinate from the journal.
bool coordinate(QJsonObject &position, const char *key, const QJsonValue &value, bool (*valid)(const QJsonValue &)) {
    if (value.isNull()) return true;
    if (!valid(value)) return false;
    position.insert(key, value);
    return true;
}

std::optional<Entry> decode(const QJsonObject &item) {
    const auto text = item["text"].toObject();
    const auto narration = item["narration"].toObject();
    const auto kobo = item["kobo"].toObject();
    const auto rowTime = utc(item["updatedAt"].toString());
    const auto textTime = utc(text["updatedAt"].toString());
    if (item["fileId"].toInt() <= 0 || !percentage(item["percentage"]) ||
        (!text["cfi"].isNull() && !text["cfi"].isString()) ||
        (!text["page"].isNull() && !index(text["page"])) ||
        (!item["updatedAt"].isNull() && rowTime.isEmpty()) ||
        (!text["updatedAt"].isNull() && textTime.isEmpty()))
        return std::nullopt;

    QJsonObject position{{"cfi", text["cfi"]}, {"pageNumber", text["page"]}, {"percentage", item["percentage"]}};
    if (!coordinate(position, "positionSeconds", narration["seconds"], nonNegative) ||
        !coordinate(position, "mediaOverlayFragment", narration["fragment"], string) ||
        !coordinate(position, "mediaOverlaySectionIndex", narration["sectionIndex"], index) ||
        !coordinate(position, "narrationPercentage", narration["percentage"], percentage) ||
        !coordinate(position, "narrationUpdatedAt", narration["updatedAt"], timestamp) ||
        !coordinate(position, "koboLocationSource", kobo["source"], string) ||
        !coordinate(position, "koboLocationType", kobo["type"], string) ||
        !coordinate(position, "koboLocationValue", kobo["value"], string) ||
        !coordinate(position, "koboContentSourceProgressPercent", kobo["contentPercent"], percentage) ||
        !coordinate(position, "koreaderProgress", item["koreader"], string))
        return std::nullopt;

    // Canonical UTC values sort chronologically. An absent row gets the earliest
    // write boundary so a competing first save takes precedence on the server.
    auto editedAt = std::max(rowTime, textTime);
    if (editedAt.isEmpty() && text["cfi"].isNull() && text["page"].isNull() &&
        item["percentage"].toDouble() == 0 && !hasOtherCoordinates(position))
        editedAt = QStringLiteral("1970-01-01T00:00:00.000Z");
    return Entry{position, editedAt};
}

} // namespace

UiMessage compatibilityError(const QJsonObject &appInfo) {
    const auto version = appInfo["version"].toString();
    static const QRegularExpression semver(
        R"(\Av?([0-9]+\.[0-9]+\.[0-9]+)(-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?\z)");
    const auto match = semver.match(version);
    if (!match.hasMatch()) return uiMessage("server_info_unavailable");
    const auto number = QVersionNumber::fromString(match.captured(1));
    if (number.toString() != match.captured(1)) return uiMessage("server_info_unavailable");
    const QVersionNumber minimum(3, 13, 0);
    if (number < minimum || (number == minimum && !match.captured(2).isEmpty()))
        return uiMessage("server_upgrade_required").arg(version);
    const auto features = appInfo["features"];
    if (features.isUndefined()) return uiMessage("reading_progress_unavailable");
    if (!features.isArray()) return uiMessage("server_info_unavailable");
    bool supported = false;
    for (const auto &feature : features.toArray()) {
        if (!feature.isString()) return uiMessage("server_info_unavailable");
        if (feature.toString() == "reading-progress") supported = true;
    }
    return supported ? UiMessage{} : uiMessage("reading_progress_unavailable");
}

std::optional<Entry> forFile(const QJsonObject &response, int id, bool byBook) {
    const auto items = response["items"].toArray();
    if (id <= 0 || (!byBook && items.size() != 1)) return std::nullopt;
    QSet<int> seen;
    std::optional<Entry> selected;
    for (const auto &value : items) {
        const auto item = value.toObject();
        const int fileId = item["fileId"].toInt();
        const auto entry = decode(item);
        if (!entry || seen.contains(fileId)) return std::nullopt;
        seen.insert(fileId);
        if (fileId == id) selected = entry;
    }
    return selected;
}

bool validCfi(const QString &cfi) {
    // The book parser verifies the coordinate. The API limits its Unicode character count.
    return cfi.size() <= 2 * maxCfiLength && cfi.isValidUtf16() && !cfi.trimmed().isEmpty() &&
           cfi.toUcs4().size() <= maxCfiLength;
}

std::optional<QJsonObject> payload(const QList<Write> &writes) {
    if (writes.isEmpty() || writes.size() > maxWrites) return std::nullopt;
    QSet<int> seen;
    QJsonArray rows;
    for (const auto &write : writes) {
        const auto &position = write.outgoing;
        const auto editedAt = utc(write.editedAt);
        if (write.fileId <= 0 || seen.contains(write.fileId) || editedAt.isEmpty() ||
            !validCfi(position["cfi"].toString()) || !percentage(position["percentage"]) ||
            hasPageNumber(position) || hasOtherCoordinates(position) ||
            (position.contains("source") && position["source"].toString() != "text"))
            return std::nullopt;
        seen.insert(write.fileId);
        const QJsonObject text{{"cfi", position["cfi"]}, {"page", QJsonValue::Null}};
        rows.append(QJsonObject{{"fileId", write.fileId}, {"kind", "text"}, {"percentage", position["percentage"]},
                                {"editedAt", editedAt}, {"text", text}});
    }
    return QJsonObject{{"writes", rows}};
}

QHash<int, Result> results(const QJsonObject &response, const QList<Write> &writes) {
    QHash<int, Result> output;
    QHash<int, QString> expected;
    for (const auto &write : writes) {
        output.insert(write.fileId, Result{});
        expected.insert(write.fileId, write.outgoing["cfi"].toString());
    }
    if (!payload(writes)) return output;
    QSet<int> seen;
    for (const auto &value : response["results"].toArray()) {
        const auto item = value.toObject();
        const int id = item["fileId"].toInt();
        if (!output.contains(id)) continue;
        auto &result = output[id];
        if (seen.contains(id)) {
            result = {};
            continue;
        }
        seen.insert(id);
        const auto progress = item["progress"].toObject();
        if (progress["fileId"].toInt() != id) continue;
        const auto entry = decode(progress);
        if (!entry) continue;
        const auto status = item["status"].toString();
        if (status == "superseded") result = {Status::Superseded, *entry};
        else if (status == "saved" && entry->position["cfi"].toString() == expected.value(id))
            result = {Status::Saved, *entry};
    }
    return output;
}

} // namespace ReadingProgress
