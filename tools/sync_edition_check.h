#pragma once
#include <QNetworkAccessManager>
#include <QNetworkReply>

static void syncEditionChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto previousPosition = position;
    const QString remote = "pbr:/webkit?##epubcfi(/6/2!/4/62/1)";
    const auto requests = [&](const QString &route) {
        return readObject(root + "/requests.json").value(route).toInt();
    };
    for (bool incoming : {false, true}) {
        position = remote;
        mode(fault, "progress_remote");
        Client client(endpoint, root + (incoming ? "/edition-incoming" : "/edition-outgoing"), nullptr, false);
        require(waitForLibrary(client) && wait(client, [&] { client.login(endpoint.toString(), "demo", "demo"); }) &&
                wait(client, [&] { client.download(0); }) && waitForMaintenance(client),
                "download a known edition with a matching reader and server position");
        auto &registry = ClientWorkerCheck::registry(client);
        if (incoming) {
            auto record = registry.record("101");
            record["progress"] = QJsonObject{};
            require(registry.saveRecord("101", record), "start with no local reading position or baseline");
            position.clear();
        } else {
            position = "pbr:/webkit?##epubcfi(/6/2!/4/8/1)";
        }
        const auto before = position;
        const auto state = registry.progressState("101", profile);
        const auto disk = [&] { return readObject(registry.recordPath("101")); };
        const int sent = progressPuts(root), writes = nativeAttempts;
        const QString get = "GET /api/v1/reading-progress?fileId=101";
        const int reads = requests(get);
        const auto sync = [&] { return wait(client, [&] { client.syncFile(101); }); };
        const auto untouched = [&] {
            return requests(get) == reads && progressPuts(root) == sent && nativeAttempts == writes &&
                   position == before && registry.progressState("101", profile) == state &&
                   disk()["progress"].toObject() == state;
        };
        const auto verifyOriginal = [&] {
            mode(fault, "");
            require(wait(client, [&] { client.verifyLibrary(); }) && !disk()["remoteFileChanged"].toBool() &&
                    untouched(), "matching file contents clear the block without changing either position");
        };
        for (const char *scenario : {"book_file_policy_duplicate", "book_file_policy_supplementary",
                                     "book_file_policy_different_format", "book_file_policy_second",
                                     "book_file_policy_fraction", "audit_new_file"}) {
            mode(fault, scenario);
            const int details = requests("GET /api/v1/books/1");
            const bool mismatch = QByteArray(scenario) == "audit_new_file";
            require(!sync() && requests("GET /api/v1/books/1") == details + 1 && untouched() &&
                    disk()["remoteFileChanged"].toBool() == mismatch,
                    qPrintable(QString("reject %1 before %2 position sync").arg(scenario, incoming ? "incoming" : "outgoing")));
        }
        mode(fault, incoming ? "book_file_policy_omitted" : "book_file_policy_null");
        require(!sync() && untouched(), "a missing length cannot clear a known mismatch");
        verifyOriginal();

        // Inspect both alternative files independently of the client's verification result.
        const QString download = "/api/v1/books/files/101/download";
        const auto replacement = [&](const char *scenario) {
            mode(fault, scenario);
            QNetworkAccessManager network;
            auto *reply = network.get(ClientWorkerCheck::sessionRequest(client, download));
            require(until([&] { return reply->isFinished(); }) && reply->error() == QNetworkReply::NoError,
                    "read the replacement EPUB from the fixture");
            return reply->readAll();
        };
        const auto original = registry.recordFile("101", registry.record("101"));
        const auto shifted = root + (incoming ? "/incoming-shifted.epub" : "/outgoing-shifted.epub");
        mode(shifted, replacement("audit_shifted"));
        const auto cfi = nativeCfi(incoming ? remote : before);
        QVariantMap first, second;
        require(epubPosition(original, cfi, nullptr, nullptr, &first) &&
                epubPosition(shifted, cfi, nullptr, nullptr, &second) && first["excerpt"] != second["excerpt"],
                "inserting an opening paragraph makes the same CFI address different text");
        require(!sync() && untouched() && disk()["remoteFileChanged"].toBool(),
                "reject shifted text before exchanging otherwise valid positions");
        verifyOriginal();

        const auto changed = replacement("changed"), local = bytes(original);
        require(changed.size() == local.size() && changed != local, "same length can conceal different EPUB bytes");
        const int downloads = requests("GET " + download);
        require(!wait(client, [&] { client.verifyLibrary(); }) && requests("GET " + download) == downloads + 1 &&
                disk()["remoteFileChanged"].toBool() && !sync() && untouched() && bytes(original) == local,
                "full verification detects a same-size replacement and blocks position sync");
        verifyOriginal();
        mode(fault, incoming ? "book_file_policy_omitted" : "book_file_policy_null");
        require(sync() && progressPuts(root) == sent + int(!incoming) && nativeAttempts == writes + int(incoming) &&
                position == (incoming ? remote : before), "an unknown length permits sync of a verified file");
    }
    position = previousPosition;
    mode(fault, "");
}
