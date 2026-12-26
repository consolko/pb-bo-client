#include "download_record.h"
#include <QJsonArray>
#include <QHash>
#include <QTextDocument>
#include <utility>

namespace DownloadRecord {
QJsonObject update(QJsonObject local, const QJsonObject &fields, const QStringList &remove) {
    for (const auto &key : remove) local.remove(key);
    for (auto it=fields.begin(); it!=fields.end(); ++it) local.insert(it.key(),it.value());
    return local;
}

static QJsonObject select(const QJsonObject &source, const QStringList &keys) {
    QJsonObject result;
    for (const auto &key : keys) if (source.contains(key)) result.insert(key,source.value(key));
    return result;
}

QJsonObject serverBook(const QJsonObject &book) {
    static const QStringList keys{"id","title","subtitle","authors","selectedFile","files","hasCover","coverVersion",
        "description","seriesName","seriesIndex","seriesMemberships","publisher","publishedDate","publishedYear",
        "language","pageCount","isbn10","isbn13","libraryName","genres","tags","rating","ratingExact","personalNote",
        "readStatus","readingProgress","collections","communityRatings","detailed"};
    auto result=select(book,keys);
    static const QStringList fileKeys{"id","format","role","filename","sizeBytes"};
    if (result.value("selectedFile").isObject())
        result["selectedFile"]=select(result.value("selectedFile").toObject(),fileKeys);
    if (result.value("files").isArray()) {
        QJsonArray files;
        for (const auto file : result.value("files").toArray()) files.append(select(file.toObject(),fileKeys));
        result["files"]=files;
    }
    return result;
}

QJsonObject detailedBook(const QJsonObject &response) {
    auto book = serverBook(response);
    const auto description = response.value("description").toString();
    if (Qt::mightBeRichText(description)) {
        QTextDocument document;
        document.setHtml(description);
        book["description"] = document.toPlainText();
    }
    book["detailed"] = true;
    return book;
}

void applyRating(QJsonObject &book, const QJsonObject &server) {
    // A server can omit the exact value when the user selects a whole star.
    // A partial response that says nothing about either field leaves both intact.
    if (server.contains("rating")) {
        book["rating"] = server.value("rating");
        book["ratingExact"] = server.value("ratingExact");
    } else if (server.contains("ratingExact")) {
        book["ratingExact"] = server.value("ratingExact");
    }
}

QJsonObject mergeBook(const QJsonObject &local, const QJsonObject &server) {
    auto patch=serverBook(server);
    if (local.value("id")!=patch.value("id")) return patch;
    if (patch.value("files").isArray()) {
        QHash<int,QJsonObject> editions;
        for (const auto entry : local.value("files").toArray()) {
            const auto file=entry.toObject();
            editions.insert(file.value("id").toInt(),file);
        }
        QJsonArray files;
        for (const auto item : patch.value("files").toArray()) {
            const auto file=item.toObject();
            files.append(update(editions.value(file.value("id").toInt()),file));
        }
        patch["files"]=files;
    }
    const auto selected=patch.value("selectedFile").toObject(), previous=local.value("selectedFile").toObject();
    if (!selected.isEmpty() && selected.value("id")==previous.value("id"))
        patch["selectedFile"]=update(previous,selected);
    if (patch.value("readStatus").isObject() && local.value("readStatus").isObject())
        patch["readStatus"]=update(local.value("readStatus").toObject(),patch.value("readStatus").toObject());
    auto result = update(local,patch);
    applyRating(result, patch);
    return result;
}

// Keep the last writer in the legacy slot. Progress and status can be written
// independently (including on failure), so each section has its own owner.
static QString sectionKey(Section section) {
    return section == Section::Progress ? "progress" : "syncStatus";
}

static QJsonObject otherProfiles(const QJsonObject &record) {
    const auto others = record.value("otherProfiles").toObject();
    // Older clients may copy extensions verbatim when replacing an edition.
    if (others.value("sha256") != record.value("sha256") ||
        others.value("format") != record.value("format").toString("epub")) return {};
    return others;
}

QJsonObject profileState(const QJsonObject &record, Section section, const QString &profile) {
    const auto key = sectionKey(section);
    const auto current = record.value(key).toObject();
    if (current.value("profile") == profile) return current;
    const auto saved = otherProfiles(record).value(key).toObject().value(profile).toObject();
    return saved.value("profile") == profile ? saved : QJsonObject{};
}

void setProfileState(QJsonObject &record, Section section, const QString &profile, QJsonObject state) {
    const auto key = sectionKey(section);
    const auto current = record.value(key).toObject();
    const auto owner = current.value("profile");
    auto others = otherProfiles(record);
    auto entries = others.value(key).toObject();
    if (owner.isString()) {
        if (owner != profile) entries.insert(owner.toString(), current);
    } else if (!current.isEmpty()) {
        // A missing owner is not the empty string reported by U634 when
        // profiles are disabled. Keep the legacy data without applying it.
        auto unassigned = others.value("unassigned").toObject();
        unassigned[key] = current;
        others["unassigned"] = unassigned;
    }
    entries.remove(profile);
    if (entries.isEmpty()) others.remove(key);
    else others[key] = entries;
    if (others.isEmpty()) record.remove("otherProfiles");
    else {
        others["sha256"] = record.value("sha256");
        others["format"] = record.value("format").toString("epub");
        record["otherProfiles"] = others;
    }
    state["profile"] = profile;
    record[key] = state;
}

void clearFileErrors(QJsonObject &record) {
    // A verified repair applies to the file in every profile, but does not
    // acknowledge anybody's pending operation, conflict or network error.
    const auto clear = [](QJsonObject &parent, const QString &key) {
        const auto status = parent.value(key).toObject();
        if (status.value("state") == "file")
            parent[key] = update(status, {}, {"state", "at", "text", "message"});
    };
    clear(record, "syncStatus");
    auto others = otherProfiles(record);
    auto statuses = others.value("syncStatus").toObject();
    if (statuses.isEmpty()) return;
    for (const auto &owner : statuses.keys()) clear(statuses, owner);
    others["syncStatus"] = statuses;
    record["otherProfiles"] = others;
}

QJsonObject withoutIntent(QJsonObject state) {
    state.remove("pending");
    state.remove("pendingLocal");
    state.remove("outgoing");
    return state;
}

QJsonObject withIntent(QJsonObject state, const ProgressIntent &intent) {
    state = withoutIntent(std::move(state));
    if (const auto *incoming = std::get_if<ApplyRemote>(&intent)) {
        state["pending"] = incoming->remote;
        state["pendingLocal"] = incoming->local;
    } else state["outgoing"] = std::get<Upload>(intent).outgoing;
    return state;
}

QJsonObject confirmedProgress(const QJsonObject &state, const QString &profile,
                              const QString &local, const QJsonObject &remote) {
    const auto current=state.value("profile")==profile ? state : QJsonObject{};
    return update(withoutIntent(current),{{"profile",profile},{"localBase",local},{"remoteBase",remote}},
                  {"conflictLocal","conflictRemote","registration"});
}

QJsonObject RegisteredCopy::record(const QJsonObject &previous,const QJsonObject &book) const {
    const bool sameBook=previous.value("bookId")==bookId;
    const bool sameEdition=sameBook && previous.value("fileId")==fileId.value;
    const auto digest=QString::fromLatin1(sha256Hex);
    const bool sameCopy=sameEdition && previous.value("sha256")==digest &&
        previous.value("format").toString("epub")==format;
    QJsonObject identity{{"bookId",bookId},{"fileId",fileId.value},{"filename",filename},{"format",format},
                         {"sha256",digest},{"bytes",bytes}};
    if (!directory.isEmpty()) identity["directory"]=directory;
    auto result=update(sameEdition ? previous : QJsonObject{},identity,
                       {"directory","invalid","remoteFileChanged","mergedInto"});
    if (!sameCopy) {
        result.remove("progress");
        result.remove("syncStatus");
        result.remove("otherProfiles");
    } else clearFileErrors(result);
    result["book"]=mergeBook(sameBook ? previous.value("book").toObject() : QJsonObject{},book);
    return result;
}
}
