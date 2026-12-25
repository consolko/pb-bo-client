#pragma once

#include "download_record.h"

// Uses private copies of the legacy and versioned on-disk libraries made by run_desktop_checks.py.
static void downloadRecordChecks(const QUrl &endpoint,const QString &root,const QString &fault) {
    const auto json=[](const QString &path) { return QJsonDocument::fromJson(bytes(path)).object(); };
    const auto write=[](const QString &path,const QJsonObject &value) { mode(path,QJsonDocument(value).toJson()); };
    const QString fixtureScope="8e5553f51b649361d36b3b98";
    const auto mockScope=QString::fromLatin1(QCryptographicHash::hash((endpoint.toString()+"\ndemo").toUtf8(),
                                                                      QCryptographicHash::Sha256).toHex().left(24));
    const QJsonObject extra{{"label","local only"},{"array",QJsonArray{1,QJsonValue::Null}},{"empty",QJsonValue::Null}};
    const auto previousProfile=profile,previousPosition=position;
    profile="default"; position.clear();
    for (const bool legacy : {true,false}) {
        const auto data=root+"/record-fixtures/"+(legacy ? "legacy" : "current");
        const auto scope=data+"/"+mockScope, path=scope+"/records/101.json";
        require(QDir(data).rename(fixtureScope,mockScope),"bind a private fixture copy to the test server");
        write(data+"/accounts.json",{{"accounts",QJsonArray{QJsonObject{{"server",endpoint.toString()},{"username","demo"}}}},{"selected",0}});
        QJsonObject original,book;
        if (legacy) {
            auto records=json(scope+"/downloads.json");
            original=records.value("101").toObject();
            auto catalog=json(scope+"/catalog.json");
            auto items=catalog.value("items").toArray();
            book=items.at(0).toObject();
            auto serverBook=book;
            serverBook["serverOnly"]=true;
            catalog["items"]=QJsonArray{serverBook};
            write(scope+"/catalog.json",catalog);
            // Two old records exercise both migration branches. A local book already has extensions.
            auto second=original; second["fileId"]=203;
            auto edition=book.value("selectedFile").toObject(); edition["id"]=203;
            auto localBook=book; localBook["selectedFile"]=edition; localBook["files"]=QJsonArray{edition}; localBook["localBook"]=extra;
            second["book"]=localBook;
            records["203"]=second;
            write(scope+"/downloads.json",records);
            require(QFile::copy(scope+"/101.epub",scope+"/203.epub"),"create a second legacy edition");
            original["book"]=book; original["filename"]="101.epub";
        } else {
            original=json(path);
            book=original.value("book").toObject();
            book["localBook"]=extra;
            auto edition=book.value("selectedFile").toObject();
            edition["localFile"]=extra;
            book["selectedFile"]=edition; book["files"]=QJsonArray{edition};
            original["book"]=book;
            write(path,original);
        }

        Client client(endpoint,data);
        require(waitForLibrary(client) && !client.localFile(0).isEmpty() && json(path)==original,
                "loading either real fixture preserves the entire expected record");
        if (legacy) {
            const auto migrated=json(scope+"/records/203.json");
            require(migrated.value("book").toObject().value("localBook")==extra &&
                    !json(path).value("book").toObject().contains("serverOnly"),"migration retains existing local metadata and filters the old server catalog");
        }
        mode(fault,"record_patch");
        require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }),"refresh the record fixture from the mock catalog");
        auto expected=original; book["readingProgress"]=QJsonValue::Null; expected["book"]=book;
        require(json(path)==expected && ClientWorkerCheck::record(client,"101")==expected,
                "explicit null changes only the requested catalog field; omitted keys and unknown descendants survive");
        if (legacy) {
            auto second=json(scope+"/records/203.json"); auto otherBook=second.value("book").toObject();
            otherBook["readingProgress"]=24; second["book"]=otherBook;
            require(ClientWorkerCheck::save(client,"203",second),"persist a distinct book-level percentage on the other copy");
        }
        auto progressBeforeDetail=original.value("progress").toObject();
        require(wait(client,[&] {
            client.showDetail(1);
            if (!legacy) {
                require(client.busy(),"metadata request is pending before the event loop can deliver its reply");
                auto newer=ClientWorkerCheck::record(client,"101");
                progressBeforeDetail["outgoing"]=QJsonObject{{"cfi",progressBeforeDetail.value("localBase")}};
                newer["progress"]=progressBeforeDetail;
                require(ClientWorkerCheck::save(client,"101",newer),"confirm a newer progress record while detail metadata is in flight");
            }
        }),"refresh real detail metadata for the stored editions");
        auto detailed=json(path);
        const auto savedBook=detailed.value("book").toObject();
        require(savedBook.value("readingProgress").isNull() && !savedBook.contains("serverOnly") &&
                savedBook.value("selectedFile")==book.value("selectedFile") &&
                detailed.value("progress")==progressBeforeDetail && detailed.value("fixtureExtension")==original.value("fixtureExtension"),
                "full detail update retains edition selection, explicit null and progress");
        for (const auto entry:savedBook.value("files").toArray()) {
            const auto edition=entry.toObject();
            require(!edition.contains("serverOnly"),"offline edition metadata excludes unknown network fields");
            if (!legacy && edition.value("id")==101) require(edition.value("localFile")==extra,"merging the same edition keeps local extension fields");
        }
        if (legacy) {
            const auto secondBook=json(scope+"/records/203.json").value("book").toObject();
            require(secondBook.value("selectedFile").toObject().value("id")==203 && secondBook.value("localBook")==extra &&
                    secondBook.value("readingProgress")==24,"one detail response retains each edition's selection and previous percentage");
            continue;
        }
        require(savedBook.value("localBook")==extra,"full detail merge keeps nested local book extensions");
        position="pbr:/webkit?##epubcfi(/6/2!/4/2/1:3)";
        mode(fault,"progress_at_2");
        {
            WorkerGate gate(ClientWorkerCheck::executor(client),&client);
            require(until([&] { return gate.entered->load(); }),"hold the worker before preparing the new intent");
            const auto previousPosition=position;
            const int beforePuts=progressPuts(root);
            client.syncFile(101);
            auto newer=ClientWorkerCheck::record(client,"101");
            newer["localAnnotation"]=extra;
            require(ClientWorkerCheck::save(client,"101",newer),"persist newer metadata while the sync worker is queued");
            require(!wait(client,[&] { gate.open(); }) && progressPuts(root)==beforePuts && position==previousPosition &&
                    json(path)==newer && ClientWorkerCheck::record(client,"101")==newer,
                    "stale intent cannot overwrite newer metadata on disk or send an external write");
        }
#ifdef BOOKORBIT_STORAGE_CHECK
        storageScope=scope; recordEntered=false; releaseRecord=false; holdRecord=true;
        client.syncFile(101);
        require(until([&] { return recordEntered.load(); }),"hold fsync of the new progress intent");
        auto late=ClientWorkerCheck::record(client,"101"); late["rejectedWhileWriting"]=true;
        const bool savedWhileBusy=ClientWorkerCheck::save(client,"101",late);
        const bool synced=wait(client,[&] { releaseRecord=true; });
        require(!savedWhileBusy && synced && !json(path).contains("rejectedWhileWriting"),
                "a second writer cannot replace a progress intent awaiting durable confirmation");
#else
        require(wait(client,[&] { client.syncFile(101); }),"apply a different exact server position on the versioned fixture");
#endif
        const auto agreed=json(path).value("progress").toObject();
        require(agreed.value("future")==original.value("progress").toObject().value("future") &&
                !agreed.contains("pending") && !agreed.contains("pendingLocal") && !agreed.contains("outgoing") &&
                agreed.value("profile")==profile,"acknowledging the position removes intent keys only and retains same-profile extensions");

        auto record=ClientWorkerCheck::record(client,"101");
        auto progress=record.value("progress").toObject();
        progress["pending"]=QJsonObject{{"cfi","old"}}; progress["outgoing"]=QJsonObject{{"cfi","old"}};
        record["progress"]=progress;
        require(ClientWorkerCheck::save(client,"101",record),"seed unfinished old-profile transfers");
        profile="second-profile"; position="pbr:/webkit?##epubcfi(/6/2!/4/2/1)";
        require(wait(client,[&] { client.syncFile(101); }),"acknowledge the equal positions for a new reader profile");
        const auto changed=json(path).value("progress").toObject();
        require(changed.value("profile")==profile && !changed.contains("future") && !changed.contains("pending") &&
                !changed.contains("outgoing"),"another profile receives its own baseline without old intents or extensions");

        mode(fault,"features");
        require(wait(client,[&] { client.refreshDetail(); }),"refresh the selected remote edition before replacement");
        require(wait(client,[&] { client.downloadSelected(); }),"replace the fixture with different EPUB content");
        auto replaced=json(path);
        require(replaced.value("sha256")!=original.value("sha256") && !replaced.contains("progress") &&
                replaced.value("fixtureExtension")==original.value("fixtureExtension") &&
                replaced.value("book").toObject().value("localBook")==extra,"new content clears coordinates and keeps record and book extensions");
        replaced["progress"]=changed;
        require(ClientWorkerCheck::save(client,"101",replaced) && QFile::remove(scope+"/"+replaced.value("filename").toString()),
                "remove the local EPUB after saving its new baseline");
        require(wait(client,[&] { client.downloadSelected(); }),"repair with the same content and format");
        const auto repaired=json(path);
        require(repaired.value("sha256")==replaced.value("sha256") && repaired.value("filename")!=replaced.value("filename") &&
                repaired.value("progress")==changed && repaired.value("fixtureExtension")==original.value("fixtureExtension"),
                "repair of identical bytes and format preserves the exact baseline");
        const DownloadRecord::RegisteredCopy changedFormat{1,FileId{101},"101.pdf",{},"pdf",
            repaired.value("sha256").toString().toLatin1(),repaired.value("bytes").toInteger()};
        const auto otherFormat=changedFormat.record(repaired,repaired.value("book").toObject());
        require(!otherFormat.contains("progress") && !otherFormat.contains("syncStatus") &&
                otherFormat.value("fixtureExtension")==repaired.value("fixtureExtension"),
                "equal SHA with a different format cannot reuse positions or statuses");
        Client restarted(endpoint,data);
        require(waitForLibrary(restarted) && ClientWorkerCheck::record(restarted,"101")==repaired,
                "the repaired full record survives a restart");
    }
    profile=previousProfile; position=previousPosition; mode(fault,"");
}
