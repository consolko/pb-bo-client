#pragma once

static void delayedRegistrationChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto data = root + "/late-registration";
    mode(fault, "features");
    auto client = std::make_unique<Client>(endpoint, data, nullptr, false);
    require(waitForLibrary(*client) && wait(*client, [&] { client->login(endpoint.toString(), "demo", "demo"); }) &&
            wait(*client, [&] { client->showDetail(1); }), "select FB2 before delayed registration");
    client->selectFile(202);
    const auto registry = [&]() -> DownloadRegistry & { return ClientWorkerCheck::registry(*client); };
    const auto retry = [&] { return wait(*client, [&] { client->syncFile(202); }); };
    const int writes = nativeAttempts, puts = progressPuts(root);
    const QString initial = "pbr:/page?page=0";
    position = initial;
    indexed = false;
    mode(fault, "fb2_restore");
    require(wait(*client, [&] { client->downloadSelected(); }) && waitForMaintenance(*client) &&
            !retry() && nativeAttempts == writes, "timeout and early retry leave the reader alone");
    const auto waiting = registry().record("202");
    const auto path = registry().recordFile("202", waiting);
    require(waiting["progress"].toObject()["registration"].isObject() && QFile::exists(path),
            "first registration survives the timeout");
    client.reset();
    history = {profile, true, {{path, {1, 0}}}};
    indexed = true;
    client = std::make_unique<Client>(endpoint, data);
    require(waitForLibrary(*client) && wait(*client, [&] { client->restoreSession(); }) &&
            waitForRecents(*client), "restore the waiting file and the account after restart");
    profile = "other";
    require(!retry() && nativeAttempts == writes && position == initial &&
            registry().progressState("202", "default").contains("registration"),
            "a different profile cannot claim the page-zero placeholder");
    profile = "default";
    const auto expectReview = [&](const char *why) {
        const auto before = position;
        require(!retry() && client->progressConflict() && nativeAttempts == writes && position == before &&
                progressPuts(root) == puts, why);
        client->dismissConflict();
        require(registry().saveRecord("202", waiting), "restore only the disposable registration fixture");
    };
    history.available = false;
    expectReview("unavailable opening history requires a choice");
    history.available = true;
    history.files[path].openTime = 15;
    expectReview("opening the book and returning to page zero requires a choice");
    position = "pbr:/word?page=0&offs=0";
    expectReview("reading before retry never replaces an exact position");
    position = initial;
    history.files[path].openTime = 0;
    auto changed = waiting;
    auto progress = changed.value("progress").toObject();
    auto registration = progress.value("registration").toObject();
    registration["file"] = QJsonObject{{"sha256", "different"}};
    progress["registration"] = registration;
    changed["progress"] = progress;
    require(registry().saveRecord("202", changed), "seed a stale edition snapshot");
    expectReview("an old registration cannot authorize a different edition");
    require(retry() && position == "pbr:/word?page=0&offs=21" && nativeAttempts == writes + 1 &&
            !registry().progressState("202", profile).contains("registration") && progressPuts(root) == puts,
            "a delayed untouched FB2 restores the exact same offset as fast registration");
    require(retry() && nativeAttempts == writes + 1 && progressPuts(root) == puts,
            "a completed restoration is not repeated");
    history = {};
}

static void syncResumeChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    delayedRegistrationChecks(endpoint, root, fault);
    const auto seed = root + "/source", data = root + "/v1";
    const QString remote = "pbr:/webkit?##epubcfi(/6/2!/4/62/1)";
    position = remote;
    mode(fault, "progress_remote");
    {
        Client source(endpoint, seed, nullptr, false);
        require(waitForLibrary(source) && wait(source, [&] { source.login(endpoint.toString(), "demo", "demo"); }) &&
                wait(source, [&] { source.download(0); }) && waitForMaintenance(source), "obtain a fixture EPUB");
        auto &registry = ClientWorkerCheck::registry(source);
        const auto original = registry.record("101");
        const auto scope = data + "/" + QFileInfo(registry.scope()).fileName();
        const QJsonObject legacy{{"fileId",101},{"bookId",1},{"bytes",original["bytes"]},{"sha256",original["sha256"]}};
        require(QDir().mkpath(scope) && QFile::copy(seed + "/accounts.json", data + "/accounts.json") &&
                QFile::copy(registry.recordFile("101", original), scope + "/101.epub") &&
                writeObject(scope + "/downloads.json", {{"101",legacy}}), "create a v1 download without a catalog");
    }
    position.clear();
    const auto requests = [&](const QString &route) { return readObject(root + "/requests.json").value(route).toInt(); };
    const QString download = "GET /api/v1/books/files/101/download", get = "GET /api/v1/reading-progress?fileId=101";
    const int downloads = requests(download), reads = requests(get), writes = nativeAttempts, puts = progressPuts(root);
    online = false;
    auto client = std::make_unique<Client>(endpoint, data);
    const auto registry = [&]() -> DownloadRegistry & { return ClientWorkerCheck::registry(*client); };
    const auto status = [&] {
        const auto variants = client->syncBookDetails("book:1").value("files").toList();
        require(variants.size() == 1, "one local edition remains in its sync group");
        return variants.first().toMap();
    };
    require(waitForLibrary(*client) && waitForMaintenance(*client) && status()["available"].toBool() &&
            status()["state"] != "file", "offline v1 migration uses the existing EPUB in sync details");
    client->showSyncFile(101);
    require(client->detailVisible() && client->detail()["bookId"].toInt() == 1 && client->detail()["fileId"].toInt() == 101 &&
            client->detail()["canSync"].toBool() && wait(*client, [&] { client->openFile(101, false); }) && opened,
            "the offline card and local opener resolve the same edition");
    client->closeDetail();
    online = true;
    require(wait(*client, [&] { client->login(endpoint.toString(), "demo", "demo"); }), "sign in with the migrated file");
    const auto sync = [&] { return wait(*client, [&] { client->syncFile(101); }); };
    online = false;
    require(!sync() && status()["available"].toBool() && nativeAttempts == writes && requests(get) == reads,
            "an offline attempt does not lose the migrated file or exchange positions");
    online = true;
    mode(fault, "book_file_policy_duplicate");
    require(!sync() && nativeAttempts == writes && requests(get) == reads && progressPuts(root) == puts,
            "a local projection never substitutes for confirmed server membership");
    mode(fault, "progress_remote");
    require(sync() && nativeAttempts == writes + 1 && position == remote && status()["state"] == "synced",
            "the migrated file syncs individually after server confirmation");
    const auto restart = [&] {
        client.reset();
        client = std::make_unique<Client>(endpoint, data);
        require(waitForLibrary(*client) && wait(*client, [&] { client->restoreSession(); }) &&
                waitForRecents(*client), "reload sync state after restart");
    };
    restart();
    const auto restored = registry().record("101").value("book").toObject();
    require(restored.value("id") == 1 && !restored.value("title").toString().isEmpty() &&
            restored.value("selectedFile").toObject().value("id") == 101 &&
            wait(*client, [&] { client->syncAll(); }) && status()["state"] == "synced" &&
            requests(download) == downloads && nativeAttempts == writes + 1 && progressPuts(root) == puts,
            "batch sync after restart needs no second download or position write");

    struct Failure { const char *code, *state; bool canSync; };
    const Failure failures[] = {
        {"close_all_books_in_the_built_in_reader_and_retry_sync", "reader", true},
        {"could_not_check_the_reader_state_positions_were_kept_unchanged_try_again", "reader_unknown", true},
        {"the_position_does_not_match_this_book", "position", true},
        {"the_position_was_recognized_but_the_book_percentage_could_not_be_b70578", "position", true},
        {"native_position_saving_is_unavailable_for_this_firmware", "firmware", false},
    };
    position.clear();
    for (const auto &failure : failures) {
        auto record = registry().record("101");
        record.remove("progress");
        require(registry().saveRecord("101", record), "start a fresh incoming operation");
        nativeRejection = uiMessage(failure.code);
        const auto reason = nativeRejection.text();
        const auto consistent = [&] {
            client->showSyncFile(101);
            const auto card = client->detail(), file = status();
            return card["pendingProgress"].toBool() && card["syncResult"] == reason && file["reason"] == reason &&
                   file["state"] == failure.state && card["syncState"] == failure.state &&
                   file["canSync"].toBool() == failure.canSync && card["canSync"].toBool() == failure.canSync;
        };
        require(!sync() && client->status() == reason && consistent(), "the initial failure and both cards agree");
        nativeRejection.clear();
        restart();
        require(consistent() && position.isEmpty(), "the same native failure and actions survive restart");
    }
    auto legacyRecord = registry().record("101");
    const auto previous = legacyRecord.value("syncStatus").toObject();
    const auto notice = uiMessage("book_downloaded_progress_result").arg(UiMessage::fromJson(previous["message"]));
    legacyRecord["syncStatus"] = DownloadRecord::update(previous, {{"state","pending"}, {"message",notice.toJson()}});
    require(registry().saveRecord("101", legacyRecord), "seed an older wrapped native error");
    restart();
    client->showSyncFile(101);
    require(status()["state"] == "firmware" && !client->detail()["canSync"].toBool() &&
            client->detail()["syncResult"] == notice.text(), "legacy pending reasons also survive upgrades");
    mode(fault, "audit_new_file");
    require(!sync() && !status()["canSync"].toBool(), "a changed edition suppresses immediate sync");
    restart();
    client->showSyncFile(101);
    require(status()["state"] == "file" && !status()["canSync"].toBool() && !client->detail()["canSync"].toBool() &&
            client->detail()["remoteFileChanged"].toBool() && status()["reason"] == client->detail()["syncResult"],
            "both views require edition recovery after restart");
}
