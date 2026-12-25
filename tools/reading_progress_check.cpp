#include "reading_progress.h"
#include "sync_decision.h"

#include <QJsonArray>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace ReadingProgress;

const QString stamp = QStringLiteral("2026-12-25T10:20:30.123Z");
const QString cfi = QStringLiteral("epubcfi(/6/2!/4/22/1)");
const QString other = QStringLiteral("epubcfi(/6/2!/4/88/1)");

void check(bool ok, const char *label) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", label);
    std::exit(1);
}

QJsonObject item(int id, const QString &point = {}) {
    const QJsonValue empty = QJsonValue::Null;
    const auto time = point.isEmpty() ? empty : QJsonValue(stamp);
    return {{"fileId", id}, {"percentage", point.isEmpty() ? 0.0 : 12.5}, {"updatedAt", time},
            {"text", QJsonObject{{"cfi", point.isEmpty() ? empty : QJsonValue(point)}, {"page", empty}, {"updatedAt", time}}},
            {"narration", QJsonObject{{"seconds", empty}, {"fragment", empty}, {"sectionIndex", empty},
                                      {"percentage", empty}, {"updatedAt", empty}}},
            {"kobo", QJsonObject{{"source", empty}, {"type", empty}, {"value", empty}, {"contentPercent", empty}}},
            {"koreader", empty}};
}

Write writeFor(int id) {
    return {id, {{"cfi", cfi}, {"percentage", 12.5}, {"source", "text"}, {"pageNumber", QJsonValue::Null}}, stamp};
}

void checkCompatibility() {
    const auto info = [](const QString &version) {
        return QJsonObject{{"version", version}, {"features", QJsonArray{"book-merge", "reading-progress"}}};
    };
    for (const auto version : {"v3.13.0", "3.13.0", "3.13.0+build.2", "3.100.0", "4.0.0"})
        check(compatibilityError(info(version)).isEmpty(), "supported server");
    for (const auto version : {"v3.12.0", "2.99.99", "3.9.9", "3.12.99", "3.13.0-rc.1"})
        check(compatibilityError(info(version)) == uiMessage("server_upgrade_required").arg(version),
              "the feature alone cannot enable conditional writes on an old server");
    for (const auto version : {"", "3.13", "3.13.0bad", "3.13.0.1", "3.013.0"})
        check(compatibilityError(info(version)) == uiMessage("server_info_unavailable"), "malformed server version");
    auto current = info("3.13.0");
    current.remove("features");
    check(compatibilityError(current) == uiMessage("reading_progress_unavailable"), "absent feature list");
    current["features"] = QJsonArray{"book-merge"};
    check(compatibilityError(current) == uiMessage("reading_progress_unavailable"), "missing reading-progress feature");
    current["features"] = QJsonArray{"reading-progress", 1};
    check(compatibilityError(current) == uiMessage("server_info_unavailable"), "malformed feature list");
    current["features"] = "reading-progress";
    check(compatibilityError(current) == uiMessage("server_info_unavailable"), "malformed feature container");
}

void checkEntries() {
    const auto single = [](const QJsonObject &value) { return forFile({{"items", QJsonArray{value}}}, 101); };
    const auto empty = item(101);
    const auto first = single(empty);
    check(first && first->editedAt == "1970-01-01T00:00:00.000Z" &&
          first->position == QJsonObject{{"cfi", QJsonValue::Null}, {"pageNumber", QJsonValue::Null}, {"percentage", 0}},
          "a truly empty row supplies the conservative first-write boundary");
    const auto stored = item(101, cfi);
    const QJsonObject list{{"items", QJsonArray{item(202, other), stored}}};
    const auto selected = forFile(list, 101, true);
    check(selected && selected->editedAt == stamp &&
          selected->position == QJsonObject{{"cfi", cfi}, {"pageNumber", QJsonValue::Null}, {"percentage", 12.5}},
          "select by file ID and keep comparison timestamps out of the flat position");
    check(!forFile(list, 101) && !forFile(list, 102, true) && !single(item(202)) &&
          !forFile({{"items", QJsonArray{stored, stored}}}, 101, true) && !forFile({}, 101),
          "reject extra, absent, mismatched and repeated file IDs");
    for (const auto &key : empty.keys()) {
        auto malformed = empty;
        malformed.remove(key);
        check(!single(malformed), "every top-level key is required, including explicit nulls");
    }
    for (const auto field : {"text", "narration", "kobo"}) {
        const auto nested = empty[field].toObject();
        for (const auto &key : nested.keys()) {
            auto malformed = empty;
            auto partial = nested;
            partial.remove(key);
            malformed[field] = partial;
            check(!single(malformed), "a missing nested coordinate must not be interpreted as empty");
        }
    }
    for (const auto &value : QJsonArray{-1, 100.1, "10", true, QJsonValue::Null}) {
        auto malformed = empty;
        malformed["percentage"] = value;
        check(!single(malformed), "invalid percentage");
    }
    auto row = stored;
    auto text = stored["text"].toObject();
    text["updatedAt"] = "2026-12-25T12:20:30.124+02:00";
    row["text"] = text;
    auto parsed = single(row);
    check(parsed && parsed->editedAt == "2026-12-25T10:20:30.124Z", "newer text time is normalized to UTC");
    row["updatedAt"] = "2026-12-25T10:20:31Z";
    parsed = single(row);
    check(parsed && parsed->editedAt == "2026-12-25T10:20:31.000Z", "newer row time wins");
    row["updatedAt"] = "2026-12-25T10:20:31";
    check(!single(row), "local time cannot stand in for the server clock");
    row["updatedAt"] = QJsonValue::Null;
    text["updatedAt"] = QJsonValue::Null;
    row["text"] = text;
    parsed = single(row);
    check(parsed && parsed->editedAt.isEmpty(), "a nonempty row without timestamps cannot authorize a write");
    text["page"] = 0;
    row["text"] = text;
    row["narration"] = QJsonObject{{"seconds", 0}, {"fragment", "chapter"}, {"sectionIndex", 0},
                                    {"percentage", 0}, {"updatedAt", stamp}};
    row["kobo"] = QJsonObject{{"source", "chapter.xhtml"}, {"type", "KoboSpan"}, {"value", "1.1"}, {"contentPercent", 0}};
    row["koreader"] = "/body/p";
    parsed = single(row);
    const QJsonObject expected{{"cfi", cfi}, {"percentage", 12.5}, {"pageNumber", 0},
        {"positionSeconds", 0}, {"mediaOverlayFragment", "chapter"}, {"mediaOverlaySectionIndex", 0},
        {"narrationPercentage", 0}, {"narrationUpdatedAt", stamp}, {"koboLocationSource", "chapter.xhtml"},
        {"koboLocationType", "KoboSpan"}, {"koboLocationValue", "1.1"}, {"koboContentSourceProgressPercent", 0},
        {"koreaderProgress", "/body/p"}};
    check(parsed && parsed->position == expected && hasPageNumber(parsed->position) && hasOtherCoordinates(parsed->position),
          "page, narration, Kobo and KOReader coordinates survive flattening, including zeros");
    text["page"] = 1.5;
    row["text"] = text;
    check(!single(row), "a page must be an integer");
    row = empty;
    auto narration = empty["narration"].toObject();
    narration["seconds"] = 0;
    row["narration"] = narration;
    parsed = single(row);
    check(parsed && parsed->editedAt.isEmpty() && hasOtherCoordinates(parsed->position),
          "even an isolated zero-second narration marker prevents a first write");
    narration["seconds"] = -1;
    row["narration"] = narration;
    check(!single(row), "negative narration time");
}

void checkPayload() {
    const auto write = writeFor(101);
    const QJsonObject expected{{"fileId", 101}, {"kind", "text"}, {"percentage", 12.5}, {"editedAt", stamp},
                               {"text", QJsonObject{{"cfi", cfi}, {"page", QJsonValue::Null}}}};
    const auto one = payload({write});
    check(one && *one == QJsonObject{{"writes", QJsonArray{expected}}}, "exact conditional text payload");
    check(!payload({}) && !payload({write, write}) && !payload({writeFor(0)}), "nonempty batch of unique positive IDs");
    QList<Write> batch;
    for (int id = 1; id <= 25; ++id) batch.append(writeFor(id));
    const auto full = payload(batch);
    check(full && full->value("writes").toArray().size() == 25, "25 writes are permitted");
    batch.append(writeFor(26));
    check(!payload(batch), "the caller cannot accidentally send 26 writes");
    auto invalid = write;
    invalid.editedAt.clear();
    check(!payload({invalid}), "never issue an unconditional write");
    invalid = write;
    invalid.outgoing["pageNumber"] = 0;
    check(!payload({invalid}), "a page cannot be silently cleared");
    invalid = write;
    invalid.outgoing["positionSeconds"] = 0;
    check(!payload({invalid}), "a narration marker cannot be silently cleared");
    invalid = write;
    invalid.outgoing["percentage"] = 101;
    check(!payload({writeFor(102), invalid}), "validate the entire batch before transmission");
    auto boundary = write;
    const QString prefix = "epubcfi(/6/2!/4/22[", suffix = "]/1)";
    const auto limit = prefix + QString(2000 - prefix.size() - suffix.size(), 'a') + suffix;
    boundary.outgoing["cfi"] = limit;
    check(validCfi(limit) && payload({boundary}), "a 2000-character CFI is transmitted intact");
    auto over = limit;
    over.insert(prefix.size(), 'b');
    boundary.outgoing["cfi"] = over;
    check(!validCfi(over) && !payload({boundary}) && !validCfi({}), "reject a 2001-character CFI without truncating it");
}

void checkResults() {
    const auto result = [](int id, const QString &status, const QJsonObject &value) {
        return QJsonObject{{"fileId", id}, {"status", status}, {"progress", value}};
    };
    QList<Write> writes;
    QJsonArray mixed;
    for (int id = 1; id <= 25; ++id) {
        writes.append(writeFor(id));
        mixed.prepend(result(id, id % 2 ? "saved" : "superseded", item(id, id % 2 ? cfi : other)));
    }
    const auto all = results({{"results", mixed}}, writes);
    check(all.size() == 25, "report one outcome per requested file");
    for (int id = 1; id <= 25; ++id) {
        const auto value = all.value(id);
        check(value.status == (id % 2 ? Status::Saved : Status::Superseded) &&
              value.entry.position["cfi"] == (id % 2 ? cfi : other) && value.entry.editedAt == stamp,
              "mixed results are matched by file ID independently of array order");
    }
    const auto success = result(1, "saved", item(1, cfi));
    auto damaged = item(6, cfi);
    damaged.remove("kobo");
    const QJsonArray partial{success, result(2, "saved", item(2, other)), result(3, "saved", item(4, cfi)),
                             result(4, "saved", item(4, cfi)), result(4, "superseded", item(4, other)),
                             result(5, "unexpected", item(5, cfi)), result(6, "saved", damaged),
                             result(30, "saved", item(30, cfi))};
    const auto outcomes = results({{"results", partial}}, writes);
    check(outcomes.size() == 25 && outcomes.value(1).status == Status::Saved && !outcomes.contains(30),
          "a partial response retains only independent confirmed results");
    for (int id = 2; id <= 25; ++id)
        check(outcomes.value(id).status == Status::Uncertain && outcomes.value(id).entry.position.isEmpty(),
              "wrong CFI, nested ID, duplicate, unknown status, malformed entry and missing outcomes stay uncertain");
    const auto absent = results({}, {writeFor(1)});
    check(absent.contains(1) && absent.value(1).status == Status::Uncertain, "a missing response confirms nothing");
}

} // namespace

int main() {
    checkCompatibility();
    checkEntries();
    checkPayload();
    checkResults();
    std::puts("PASS: BookOrbit reading progress contract");
    return 0;
}
