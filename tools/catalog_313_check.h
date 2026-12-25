#pragma once

#include <QScopedValueRollback>

// Keep this end-to-end profile separate from the position and batch fixtures.
static void checkCatalog313(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto data = root + "/catalog-313";
    QScopedValueRollback profile(fakeProfile, QStringLiteral("default"));
    QScopedValueRollback position(fakePosition, QString{});
    QScopedValueRollback completed(fakeCompleted, false);
    QScopedValueRollback reader(fakeReader, ReaderFileState::Closed);
    QScopedValueRollback applied(appliedCfi, QString{});
    Client client(endpoint, data, nullptr, false);
    write(fault, "rating_half");
    require(waitForLibrary(client) && wait(client, [&] { client.login(client.server(), "demo", "demo"); }),
            "authenticate an isolated catalog profile");

    const QString query = "POST /api/v1/books/query";
    const QString accepted(200, QChar('x')), tooLong = accepted + 'y';
    const auto initial = requests(root, query);
    require(wait(client, [&] { client.refresh(0, accepted); }) && client.catalogQuery() == accepted &&
            requests(root, query) == initial + 1, "catalog query accepts exactly 200 characters");
    const int networkBefore = networkConnectCalls;
    require(!wait(client, [&] { client.refresh(0, tooLong); }) &&
            client.status() == uiMessage("catalog_query_too_long").text() &&
            requests(root, query) == initial + 1 && networkBefore == networkConnectCalls &&
            client.catalogQuery() == accepted && !client.canRetry(),
            "201 characters report the limit before network access and keep the last successful page");
    client.showDownloaded(true);
    client.searchDownloaded(tooLong);
    require(client.localQuery() == tooLong, "the local search still accepts 201 characters");
    client.searchDownloaded({});
    require(wait(client, [&] { client.refresh(0, {}); }) && wait(client, [&] { client.showDetail(1); }) &&
            client.detail()["ratingExact"].toDouble() == 4.5 && client.detail()["rating"].toInt() == 5 &&
            wait(client, [&] { client.downloadSelected(); }) && waitForMaintenance(client),
            "download a card carrying the exact half star alongside its rounded rating");

    const auto scope = ClientWorkerCheck::scope(client);
    const auto recordPath = scope + "/records/101.json";
    const auto cached = [&] { return readObject(recordPath).value("book").toObject(); };
    const auto offlineCard = [&] {
        Client reopened(endpoint, data);
        require(waitForLibrary(reopened), "reopen the cached rating without a session restore");
        reopened.showDownloaded(true);
        reopened.showDetail(1);
        const auto card = reopened.detail();
        require(card.value("fileId").toInt() == 101 && card.value("downloaded").toBool(),
                "offline details preserve the selected edition");
        return card;
    };
    require(cached().value("ratingExact") == 4.5 && offlineCard().value("ratingExact").toDouble() == 4.5,
            "4.5 survives a restart and does not round to the integer fallback");
    write(fault, "rating_whole");
    require(wait(client, [&] { client.refreshDetail(); }) && cached().value("rating") == 3 &&
            !cached().contains("ratingExact") && !offlineCard().contains("ratingExact"),
            "a whole rating without ratingExact removes the previous half star");
    write(fault, "rating_fallback");
    require(wait(client, [&] { client.refreshDetail(); }) && cached().value("ratingExact").isNull() &&
            offlineCard().value("rating").toInt() == 2, "explicit null keeps the integer fallback");
    client.closeDetail();
    write(fault, "rating_half");
    require(wait(client, [&] { client.refresh(0, {}); }) && cached().value("ratingExact") == 4.5,
            "catalog page updates restore a fractional rating");
    write(fault, "rating_clear");
    require(wait(client, [&] { client.refresh(0, {}); }) && cached().value("ratingExact").isNull() &&
            cached().value("rating").isNull() && QJsonObject::fromVariantMap(offlineCard()).value("rating").isNull() &&
            wait(client, [&] { client.showDetail(1); }) &&
            QJsonObject::fromVariantMap(client.detail()).value("ratingExact").isNull(),
            "removing the rating survives both page update and restart");

    client.selectFile(201);
    require(wait(client, [&] { client.downloadSelected(); }) && waitForMaintenance(client),
            "download a second edition before merging the book");
    client.selectFile(101);
    auto record = ClientWorkerCheck::record(client, "101");
    const QJsonObject remote{{"cfi", "epubcfi(/6/2!/4/42/1)"}, {"percentage", 42}, {"pageNumber", QJsonValue::Null}};
    const QJsonObject journal{{"profile", fakeProfile}, {"localBase", "epubcfi(/6/2!/4/10/1)"},
        {"remoteBase", remote}, {"outgoing", remote}, {"conflictRemote", remote},
        {"conflictLocal", "epubcfi(/6/2!/4/62/1)"}, {"futureProgress", 17}};
    record["progress"] = journal;
    record["futureField"] = QJsonValue::Null;
    auto book = record.value("book").toObject();
    book["futureBook"] = true;
    auto selected = book.value("selectedFile").toObject();
    selected["futureFile"] = 12;
    book["selectedFile"] = selected;
    record["book"] = book;
    require(ClientWorkerCheck::save(client, "101", record), "seed an unreconciled journal and unknown fields");
    const auto path = RegistryStorage::availableRecord(scope, "101", record);
    const auto sha = digestFile(path);
    const auto stamp = fileStamp(path);
    const auto other = contents(scope + "/records/201.json");
    const auto editionIntact = [&] {
        const auto now = readObject(recordPath);
        return now.value("fileId") == 101 && now.value("progress") == journal && now.value("futureField").isNull() &&
               now.value("book").toObject().value("futureBook") == true &&
               now.value("book").toObject().value("selectedFile").toObject().value("futureFile") == 12 &&
               now.value("sha256").toString().toLatin1() == sha && digestFile(path) == sha &&
               fileStamp(path) == stamp && RegistryStorage::availableRecord(scope, "101", now) == path;
    };
    const QString target = "GET /api/v1/books/77", body = "GET /api/v1/books/files/101/download";
    const QString incoming = "GET /api/v1/reading-progress?fileId=101", outgoing = "PUT /api/v1/reading-progress";
    const auto targets = requests(root, target), bodies = requests(root, body);
    const auto reads = requests(root, incoming), writes = requests(root, outgoing);
    write(fault, "book_missing");
    require(!wait(client, [&] { client.refreshDetail(); }) && requests(root, target) == targets &&
            requests(root, body) == bodies && readObject(recordPath) == record,
            "ordinary HTTP 404 never follows a merge or rewrites a local record");
    write(fault, "book_merged_changed");
    fakePosition = "pbr:/webkit?##epubcfi(/6/2!/4/62/1)";
    const auto localBefore = fakePosition, appliedBefore = appliedCfi;
    require(!wait(client, [&] { client.syncFile(101); }) && requests(root, target) == targets + 1 &&
            requests(root, body) == bodies + 1 && requests(root, incoming) == reads && requests(root, outgoing) == writes &&
            fakePosition == localBefore && appliedCfi == appliedBefore && readObject(recordPath).value("bookId") == 1 &&
            readObject(recordPath).value("remoteFileChanged").toBool() && readObject(recordPath).value("mergedInto") == 77 &&
            editionIntact(), "same-size different server bytes block sync before reading or writing a position");
    write(fault, "book_merged_missing");
    require(!wait(client, [&] { client.refreshDetail(); }) && requests(root, target) == targets + 2 &&
            requests(root, body) == bodies + 1 && client.detail().value("bookId").toInt() == 1 &&
            !wait(client, [&] { client.syncFile(101); }) && requests(root, outgoing) == writes && editionIntact(),
            "a target without the file cannot steal its journal or initiate a download");
    write(fault, "book_merged_changed");
    require(!wait(client, [&] { client.downloadSelected(); }) && requests(root, body) == bodies + 2 &&
            client.detail().value("bookId").toInt() == 1 && editionIntact(),
            "download repair cannot silently replace a different edition on BOOK_MERGED");
    write(fault, "book_merged");
    require(wait(client, [&] { client.refreshDetail(); }) && requests(root, body) == bodies + 3 &&
            client.detail().value("bookId").toInt() == 77 && client.detail().value("fileId").toInt() == 101 &&
            client.detail().value("title") == "Merged book" && readObject(recordPath).value("bookId") == 77 &&
            !readObject(recordPath).contains("remoteFileChanged") && !readObject(recordPath).contains("mergedInto") &&
            ClientWorkerCheck::bookFiles(client, 1) == QStringList{"201"} &&
            ClientWorkerCheck::bookFiles(client, 77) == QStringList{"101"} &&
            contents(scope + "/records/201.json") == other && editionIntact(),
            "matching membership and SHA move only the verified edition with its journal and metadata");
    client.closeDetail();
    client.showDownloaded(true);
    client.showDetail(1);
    require(client.detail().value("fileId").toInt() == 201 && wait(client, [&] { client.refreshDetail(); }) &&
            ClientWorkerCheck::bookFiles(client, 1).isEmpty() &&
            ClientWorkerCheck::bookFiles(client, 77) == QStringList{"101", "201"} &&
            readObject(scope + "/file-choices.json").value("77") == 101,
            "separately verifying the other edition does not replace the original selection");
    Client reopened(endpoint, data);
    require(waitForLibrary(reopened) && reopened.books().size() == 1 && reopened.localFile(0) == path &&
            ClientWorkerCheck::record(reopened, "101").value("progress") == journal && editionIntact(),
            "restart retains both verified editions, selection, SHA and unresolved position");
    write(fault, "");
}
