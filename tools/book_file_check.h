#pragma once
#include "book_file.h"

#ifdef BOOKORBIT_DESKTOP_CHECK
static void checkStreamedBookLimit(const QUrl &endpoint, const QString &root, const QString &fault) {
    Client client(endpoint, root + "/streamed-book-limit", nullptr, false);
    require(waitForLibrary(client), "streamed limit test has an isolated account directory");
    write(fault, "book_file_policy_stream_limit");
    require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }) &&
            wait(client, [&] { client.showDetail(1); }), "load the download-only edition without declared size");
    const auto edition = client.detail()["files"].toList().value(0).toMap();
    require(!edition.contains("sizeBytes") && edition["id"].toInt() == 205 && edition["supported"].toBool() &&
            !edition["readable"].toBool(), "streamed edition is eligible without a size estimate");
    const QString route = "GET /api/v1/books/files/205/download";
    const int before = requests(root, route);
    auto transfer = [&] {
        bool completed = false, success = false;
        const auto connection = QObject::connect(&client, &Client::completed, &client, [&](const QString &operation, bool ok) {
            if (operation == "download") { completed = true; success = ok; }
        });
        client.downloadSelected();
        const bool settled = waitUntil([&] { return completed && !client.busy(); }, 150000);
        QObject::disconnect(connection);
        require(settled, "streamed download emits completion within 150 seconds");
        return success;
    };
    require(transfer() && requests(root, route) == before + 1,
            "an actual 100 MiB response without declared size completes");
    const auto record = ClientWorkerCheck::record(client, "205");
    const auto scope = ClientWorkerCheck::scope(client);
    const auto onDisk = contents(scope + "/records/205.json");
    const auto path = client.localFile(0);
    QCryptographicHash expected(QCryptographicHash::Sha256);
    const QByteArray chunk(1024 * 1024, 'A');
    for (int i = 0; i < 100; ++i) expected.addData(chunk);
    const auto digest = expected.result().toHex();
    require(record.value("fileId").toInt() == 205 && record.value("bytes").toInteger() == maxBook &&
            record.value("sha256").toString().toLatin1() == digest && QFileInfo(path).size() == maxBook &&
            digestFile(path) == digest && QJsonDocument::fromJson(onDisk).object() == record,
            "the complete 100 MiB file and its independently calculated digest are registered on disk");
    write(fault, "book_file_policy_stream_over");
    require(!transfer() && requests(root, route) == before + 2,
            "the same file ID rejects an actual 100 MiB plus one byte response without declared size");
    require(client.localFile(0) == path && QFileInfo(path).size() == maxBook && digestFile(path) == digest &&
            ClientWorkerCheck::record(client, "205") == record && contents(scope + "/records/205.json") == onDisk,
            "oversized streamed replacement preserves the original file, SHA-256 and registry record");
    const QDir folder(scope);
    require(waitUntil([&] { return folder.entryList({"*.part*"}, QDir::Files | QDir::Hidden).isEmpty(); }) &&
            folder.entryList({"205-*.m4b"}, QDir::Files) == QStringList{QFileInfo(path).fileName()},
            "oversized streamed replacement leaves no partial file or extra edition");
}
#endif

static void checkBookFiles(const QUrl &endpoint, const QString &root, const QString &fault) {
    const QJsonObject primary{{"id", 101}, {"role", "primary"}, {"format", " EPUB "}};
    const auto unspecified = Edition::fromJson(primary);
    require(unspecified.format == "epub" && unspecified.canDownload() && !unspecified.declaredBytes &&
            unspecified.matchesReceivedBytes(maxBook) && !unspecified.matchesReceivedBytes(maxBook + 1),
            "unknown declared size keeps the exact content limit");
    for (const QString &format : {QString("kepub"), QString("pdf"), QString("fb2"), QString("m4b")}) {
        auto file = primary;
        file["format"] = format;
        const auto edition = Edition::fromJson(file);
        require(edition.canDownload() && edition.readable({}) == (format == "pdf" || format == "fb2") &&
                edition.supportsPosition() == (format == "fb2") && !edition.canSync({}),
                "edition distinguishes downloading, native reading and exact position support");
    }
    auto limit = primary;
    limit["sizeBytes"] = maxBook;
    require(Edition::fromJson(limit).matchesReceivedBytes(maxBook) &&
            !Edition::fromJson(limit).matchesReceivedBytes(maxBook - 1),
            "known size accepts exactly 100 MiB and rejects a short body");

    Client client(endpoint, root + "/book-file-policy", nullptr, false);
    require(waitForLibrary(client), "file policy starts on an isolated empty registry");
    write(fault, "book_file_policy_omitted");
    require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }), "file policy test authenticates");
    struct Case { const char *mode; DownloadReason reason; bool transferSucceeds; };
    const Case cases[] = {
        {"negative", DownloadReason::InvalidMetadata, false}, {"fraction", DownloadReason::InvalidMetadata, false},
        {"string", DownloadReason::InvalidMetadata, false}, {"over", DownloadReason::TooLarge, false},
        {"unknown", DownloadReason::UnknownFormat, false}, {"empty", DownloadReason::NoFile, false},
        {"zero", DownloadReason::Allowed, false}, {"limit", DownloadReason::Allowed, false},
        {"omitted", DownloadReason::Allowed, true}, {"null", DownloadReason::Allowed, true},
        {"negative", DownloadReason::InvalidMetadata, false}, {"second", DownloadReason::Allowed, true},
        {"empty", DownloadReason::NoFile, false}
    };
    bool haveLocalCopy = false;
    for (const auto &test : cases) {
        write(fault, QByteArray("book_file_policy_") + test.mode);
        require(wait(client, [&] { client.refresh(0, {}); }), "load file metadata policy case");
        require(wait(client, [&] { client.showDetail(1); }), "open file policy case");
        const auto detail = client.detail();
        const bool allowed = test.reason == DownloadReason::Allowed;
        const auto reason = downloadMessage(test.reason).text();
        require(detail["supported"].toBool() == allowed && detail["downloadReason"].toString() == reason,
                "book card and download policy have the same eligibility and reason");
        for (const auto &item : detail["files"].toList()) {
            const auto file = item.toMap();
            require(file["supported"].toBool() == allowed && file["downloadReason"].toString() == reason,
                    "format dialog uses the selected file's eligibility and reason");
        }
        const QString route = test.mode == QByteArray("second") ? "GET /api/v1/books/files/102/download" : "GET /api/v1/books/files/101/download";
        const auto before = requests(root, route);
        require(wait(client, [&] { client.downloadSelected(); }) == test.transferSucceeds &&
                requests(root, route) == before + int(allowed), "only an eligible file issues a body request");
        if (!allowed) require(client.status() == reason, "downloader reports the reason shown in the book card");
        if (detail["downloaded"].toBool() && !allowed)
            require(client.detail()["downloaded"].toBool() && client.detail()["readable"].toBool(),
                    "rejecting download metadata preserves the verified local reader action");
        haveLocalCopy = haveLocalCopy || test.transferSucceeds;
        if (test.mode == QByteArray("empty") && haveLocalCopy) {
            const auto localEditions = client.detail()["localEditions"].toList();
            require(localEditions.size() == 2, "empty remote catalog retains both readable local editions");
            QSet<int> openedIds;
            for (const auto &entry : localEditions) {
                const auto local = entry.toMap();
                const int id = local["fileId"].toInt();
                const auto record = ClientWorkerCheck::record(client, QString::number(id));
                const auto localRoute = QString("GET /api/v1/books/files/%1/download").arg(id);
                const auto bodyRequests = requests(root, localRoute);
                opened = false;
                require(wait(client, [&] { client.openFile(id, false); }) && opened &&
                        QFileInfo(openedReaderPath).fileName() == record.value("filename").toString() &&
                        requests(root, localRoute) == bodyRequests, "open the selected local edition without a body request");
                openedIds.insert(id);
            }
            require(openedIds == QSet<int>{101, 102}, "both copies retain their registered file identities");
        }
        client.closeDetail();
    }
    write(fault, "");
}
