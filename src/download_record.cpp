#include "download_record.h"
#include <QJsonArray>
#include <QHash>
#include <QTextDocument>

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

QJsonObject confirmedProgress(const QJsonObject &state, const QString &profile,
                              const QString &local, const QJsonObject &remote) {
    const auto current=state.value("profile")==profile ? state : QJsonObject{};
    return update(current,{{"profile",profile},{"localBase",local},{"remoteBase",remote}},
                  {"pending","pendingLocal","outgoing","conflictLocal","conflictRemote"});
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
                       {"directory","invalid","remoteFileChanged","mergedInto","syncStatus"});
    if (!sameCopy) result.remove("progress");
    result["book"]=mergeBook(sameBook ? previous.value("book").toObject() : QJsonObject{},book);
    return result;
}
}
