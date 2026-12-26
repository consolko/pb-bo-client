#pragma once

static void journalTransitionChecks() {
    using namespace DownloadRecord;
    const QString local = "L";
    const QJsonObject remote{{"cfi","R"}}, outgoing{{"cfi",local}};
    const QJsonObject base{{"profile","A"},{"localBase","B"},{"extension",QJsonObject{{"new",42}}}};
    const auto incoming = withIntent(base, ApplyRemote{remote,local});
    const auto sending = withIntent(base, Upload{outgoing});
    const auto dual = update(incoming, {{"outgoing",outgoing}});
    const auto conflict = update(incoming, {{"conflictLocal",local},{"conflictRemote",remote}});
    for (const auto &old : {base, incoming, sending, dual, conflict}) {
        const auto clean = withoutIntent(old);
        require(withoutIntent(clean) == clean && clean["extension"] == base["extension"] &&
                clean["localBase"] == "B" && !clean.contains("pending") && !clean.contains("pendingLocal") &&
                !clean.contains("outgoing"), "retiring any old operation is idempotent and preserves the baseline");
        for (const ProgressIntent &action : {ProgressIntent{ApplyRemote{remote,local}}, ProgressIntent{Upload{outgoing}}}) {
            const auto next = withIntent(old,action);
            const auto parsed = QJsonDocument::fromJson(QJsonDocument(next).toJson()).object();
            require(parsed == next && withIntent(parsed,action) == parsed && withoutIntent(parsed) == clean &&
                    parsed.contains("pending") == std::holds_alternative<ApplyRemote>(action) &&
                    parsed.contains("pendingLocal") == parsed.contains("pending") &&
                    parsed.contains("outgoing") != parsed.contains("pending"), "serialize exactly one intent once or repeatedly");
        }
        const auto ack = confirmedProgress(old,"A",local,remote);
        require(confirmedProgress(ack,"A",local,remote) == ack && withoutIntent(ack) == ack &&
                !ack.contains("conflictRemote") && !ack.contains("conflictLocal"), "confirmation clears every previous operation");
    }
    for (const auto action : {SyncDecision::Upload, SyncDecision::ApplyRemote, SyncDecision::Unchanged, SyncDecision::Conflict})
        require(recoverSync(action,dual,local,remote) == SyncDecision::Conflict &&
                recoverSync(action,conflict,local,remote) == SyncDecision::Conflict &&
                recoverSync(action,base,local,remote) == action && recoverSync(action,sending,local,remote) == action &&
                recoverSync(action,incoming,local,remote) == SyncDecision::ApplyRemote &&
                recoverSync(action,incoming,"moved",remote) == action, "only a matching unopposed incoming retry can override comparison");

    QJsonObject record{{"sha256","digest"},{"progress",dual},{"syncStatus",QJsonObject{{"profile","A"},{"state","file"},{"new",42}}}};
    setProfileState(record,Section::Progress,"B",{{"localBase","B2"}});
    setProfileState(record,Section::Status,"B",{{"state","network"}});
    clearFileErrors(record);
    require(profileState(record,Section::Progress,"A") == dual && profileState(record,Section::Progress,"").isEmpty() &&
            profileState(record,Section::Status,"A") == QJsonObject{{"profile","A"},{"new",42}} &&
            profileState(record,Section::Status,"B")["state"] == "network", "repair clears only file errors across profiles");
    auto other = record;
    other["sha256"]="changed";
    require(profileState(other,Section::Progress,"A").isEmpty(), "an archived journal cannot cross a changed edition");
    record.remove("progress");
    record.remove("syncStatus");
    require(profileState(record,Section::Progress,"B").isEmpty() && profileState(record,Section::Progress,"A") == dual,
            "removing B's state leaves the legacy A journal available");
    setProfileState(record,Section::Progress,"A",dual);
    const auto migrated = record;
    setProfileState(record,Section::Progress,"A",profileState(record,Section::Progress,"A"));
    require(record == migrated, "writing a migrated journal again preserves the record");

    // Only the explicit empty string names a profile. A missing or malformed
    // owner must not authorize recovery for the first reader after an upgrade.
    for (const auto &owner : {QJsonValue(QJsonValue::Undefined), QJsonValue(QJsonValue::Null), QJsonValue(1)}) {
        auto legacy = dual;
        legacy["profile"] = owner;
        QJsonObject old{{"sha256","digest"},{"progress",legacy},{"syncStatus",legacy}};
        for (const auto section : {Section::Progress, Section::Status}) {
            require(profileState(old,section,"").isEmpty() && profileState(old,section,"default").isEmpty(),
                    "an unassigned legacy journal never belongs to the default reader");
            setProfileState(old,section,"",{{"tag","empty"}});
            setProfileState(old,section,"default",{{"tag","named"}});
            require(profileState(old,section,"")["tag"] == "empty" && profileState(old,section,"default")["tag"] == "named",
                    "the unnamed profile and a profile named default have independent state");
        }
        const auto restored = QJsonDocument::fromJson(QJsonDocument(old).toJson()).object();
        const auto unassigned = restored["otherProfiles"].toObject()["unassigned"].toObject();
        require(restored == old && unassigned["progress"] == legacy && unassigned["syncStatus"] == legacy,
                "migration preserves unassigned data including unknown fields without exposing old intents");
    }
}

// Exercise the real network, persistence and batch paths with a controllable reader.
// Each scenario runs against its own mock server and a disposable account.
static void syncRecoveryChecks(const QUrl &endpoint, const QString &root, const QString &fault, const QString &scenario) {
    const auto data = root + "/recovery";
    const QString first = "epubcfi(/6/2!/4/6/1)", local = "epubcfi(/6/2!/4/8/1)", remote = "epubcfi(/6/2!/4/62/1)";
    const QString prefix = "pbr:/webkit?##";
    profile = "default";
    position = prefix + remote;
    mode(fault, "progress_remote");
    auto client = std::make_unique<Client>(endpoint, data, nullptr, false);
    require(waitForLibrary(*client) && wait(*client, [&] { client->login(endpoint.toString(), "demo", "demo"); }) &&
            wait(*client, [&] { client->download(0); }) && waitForMaintenance(*client), "prepare an isolated EPUB");
    const auto registry = [&]() -> DownloadRegistry & { return ClientWorkerCheck::registry(*client); };
    const auto journal = [&] { return registry().progressState("101", profile); };
    const auto restart = [&] {
        client.reset();
        client = std::make_unique<Client>(endpoint, data);
        require(waitForLibrary(*client) && wait(*client, [&] { client->restoreSession(); }) &&
                waitForRecents(*client), "restart and restore the same account");
    };
    const auto seed = [&](bool ambiguous = false) {
        position = prefix + local;
        mode(fault, "progress_remote");
        auto record = registry().record("101");
        const auto base = ambiguous ? remote : first;
        QJsonObject state{{"profile", profile}, {"localBase", base}, {"remoteBase", QJsonObject{{"cfi", base}}},
                          {"extension", "keep"}};
        if (ambiguous) {
            state["pending"] = QJsonObject{{"cfi", remote}, {"percentage", 40}, {"pageNumber", QJsonValue::Null}};
            state["pendingLocal"] = local;
            state["outgoing"] = QJsonObject{{"cfi", local}};
        }
        record["progress"] = state;
        record.remove("syncStatus");
        require(registry().saveRecord("101", record), "seed the last agreed position");
        require(!wait(*client, [&] { client->syncFile(101); }) && client->progressConflict() &&
                journal()["conflictLocal"] == local && journal()["conflictRemote"].toObject()["cfi"] == remote,
                "divergent positions require a fresh explicit choice");
    };
    const auto retry = [&](bool batch, bool success) {
        const auto before = position;
        const int writes = nativeAttempts, puts = progressPuts(root);
        const auto reads = [&] { return readObject(root + "/requests.json")["GET /api/v1/reading-progress?fileId=101"].toInt(); };
        const int gets = reads();
        const bool ok = wait(*client, [&] { if (batch) client->syncAll(); else client->syncFile(101); });
        require(ok == success && position == before && nativeAttempts == writes && progressPuts(root) == puts &&
                reads() == gets + 1, "retry re-reads both sides without replaying either write");
        const auto state = journal();
        require(readObject(registry().recordPath("101"))["progress"] == state && state["extension"] == "keep" &&
                !state.contains("pending") && !state.contains("pendingLocal") &&
                !state.contains("outgoing") && (success ? state["localBase"] == nativeCfi(before) :
                state["conflictLocal"] == local && state["conflictRemote"].toObject()["cfi"] == remote),
                "reconciled journal preserves extensions and only the appropriate outcome");
        client->dismissConflict();
    };
    if (scenario == "legacy_intents") {
        const int writes = nativeAttempts, puts = progressPuts(root);
        seed(true);
        require(nativeAttempts == writes && progressPuts(root) == puts, "legacy double intent cannot trigger either write");
        client->dismissConflict();
        restart();
        retry(true, false);
        retry(false, false);
        return;
    }
    const auto reject = [&](bool chooseReader, bool afterSave) {
        const int writes = nativeAttempts, puts = progressPuts(root);
        if (chooseReader) mode(fault, afterSave ? "lost_put_response" : "reject_put_before_save");
        else readerFailure = afterSave ? ReaderFailure::AfterSave : ReaderFailure::BeforeSave;
        const bool ok = wait(*client, [&] { client->resolveProgress(chooseReader); });
        readerFailure = ReaderFailure::None;
        mode(fault, "");
        require(!ok && client->progressConflict() && nativeAttempts == writes + !chooseReader &&
                progressPuts(root) == puts + chooseReader, "only the newly selected action was attempted");
        const auto saved = journal();
        require(saved.contains("pending") == !chooseReader && saved.contains("pendingLocal") == !chooseReader &&
                saved.contains("outgoing") == chooseReader && saved["localBase"] == first,
                "exactly one intent survives failure and the agreed position does not move");
    };
    if (scenario == "profile") {
        seed();
        reject(true, false);
        const auto original = journal();
        const auto status = [&] { return DownloadRecord::profileState(registry().record("101"), DownloadRecord::Section::Status, profile); };
        const auto originalStatus = status();
        const auto originalMessage = client->books().first().toMap()["syncResult"];
        require(originalStatus["profile"] == profile && originalStatus["message"].isObject() &&
                !originalMessage.toString().isEmpty(), "A has a saved status and a visible result");
        client->dismissConflict();
        for (const auto &other : QStringList{"reader-B", "", "no-position"}) {
            profile = other;
            position = other == "no-position" ? QString{} : prefix + remote;
            const int writes = nativeAttempts, puts = progressPuts(root);
            client->refreshRecents();
            require(waitForRecents(*client) && journal().isEmpty() && status().isEmpty() &&
                    client->books().first().toMap()["syncResult"].toString().isEmpty() &&
                    wait(*client, [&] { client->syncFile(101); }) && journal()["localBase"] == remote &&
                    !journal().contains("extension") && nativeAttempts == writes + int(other=="no-position") &&
                    progressPuts(root) == puts && position == prefix + remote, "each new profile receives its own baseline");
            require(registry().progressState("101", "default") == original, "other profile preserves A's full journal");
        }
        profile = "default";
        position = prefix + local;
        client->refreshRecents();
        require(waitForRecents(*client) && client->books().first().toMap()["syncResult"] == originalMessage,
                "returning to A restores only A's cached message");
        const auto scope = registry().scope();
        const auto saved = registry().record("101");
        require(client->configure(endpoint.toString(), "other-account") && waitForLibrary(*client) &&
                registry().scope() != scope && journal().isEmpty() && status().isEmpty(),
                "a second account cannot see the first account's reading history");
        auto independent = DownloadRecord::update(saved, {}, {"progress","syncStatus","otherProfiles","directory"});
        DownloadRecord::setProfileState(independent, DownloadRecord::Section::Progress, profile, {{"localBase",first}});
        require(registry().saveRecord("101", independent) && journal()["localBase"] == first &&
                registry().progressState("101", "reader-B").isEmpty() &&
                client->configure(endpoint.toString(), "demo") && waitForLibrary(*client) &&
                registry().scope() == scope && registry().record("101") == saved,
                "writing the same profile and file ID in another account leaves every original journal intact");
        restart();
        require(journal() == original && status() == originalStatus && client->syncBooks().first().toMap()["state"] == "conflict" &&
                registry().progressState("101", "no-position")["localBase"] == remote &&
                registry().progressState("101", "reader-B")["localBase"] == remote &&
                registry().progressState("101", "")["localBase"] == remote, "all four journals and A's full status survive restart");
        client->inspectConflict(101);
        require(until([&] { return !client->busy() && client->progressConflict(); }) &&
                client->conflictPositions().size() == 2, "A can still inspect both positions");
        client->dismissConflict();
        retry(true, false);
        require(registry().progressState("101", "reader-B")["localBase"] == remote, "saving A does not discard B");
        return;
    }
    require(scenario == "direction", "known synchronization scenario");
    for (bool readerFirst : {false, true}) for (bool afterSave : {false, true})
        for (bool reboot : {false, true}) for (bool batch : {true, false}) {
            seed();
            reject(readerFirst, false);
            reject(!readerFirst, afterSave);
            client->dismissConflict();
            if (reboot) restart();
            retry(batch, afterSave);
        }
    for (bool chooseReader : {false, true}) for (bool batch : {false, true}) {
        seed();
        reject(chooseReader, false);
        client->dismissConflict();
        restart();
        retry(batch, false);
    }
}
