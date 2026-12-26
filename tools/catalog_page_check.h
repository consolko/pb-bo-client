#pragma once

static void catalogPageChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    mode(fault, "");
    Client client(endpoint, root + "/catalog-pages", nullptr, false);
    require(waitForLibrary(client) && wait(client, [&] { client.login(endpoint.toString(), "demo", "demo"); }) &&
            wait(client, [&] { client.download(0); }) && waitForMaintenance(client),
            "U01 seed the local metadata for book 1");
    const auto requestCount = [&](const QString &route) { return readObject(root + "/requests.json")[route].toInt(); };
    const QString catalog = "POST /api/v1/books/query", collection = "GET /api/v1/collections/12/books";
    const auto file = ClientWorkerCheck::registry(client).recordPath("101");
    const auto record = bytes(file);
    const auto books = client.books();
    auto *model = static_cast<LibraryModel *>(client.bookModel());
    int publications = 0;
    QObject::connect(&client, &Client::browseResultsChanged, &client, [&] { ++publications; });
    for (const auto *invalid : {"page_bad_duplicate", "page_bad_id", "page_bad_fraction", "page_bad_overflow",
                                "page_bad_size", "page_bad_number", "page_bad_short", "page_bad_extra"}) {
        mode(fault, invalid);
        const auto count = requestCount(catalog);
        require(!wait(client, [&] { client.refresh(0, "книга"); }) && client.canRetry() &&
                client.page() == 0 && client.total() == 3 && client.catalogQuery().isEmpty() &&
                client.books() == books && model->rowFor(1) == 0 && publications == 0 &&
                bytes(file) == record && requestCount(catalog) == count + 1, invalid);
    }

    const QString filter = "Книга коллекции";
    for (bool inCollection : {false, true}) {
        mode(fault, "features");
        const QString route = inCollection ? collection : catalog;
        require(wait(client, [&] {
            if (inCollection) client.openCollection(12, "Shared");
            else client.refresh();
        }) && client.total() == 23 && client.page() == 0, "U01 load a full page");
        const auto previous = client.books();
        for (const auto *failure : {"page_shrink_twice", "page_shrink_error"}) {
            mode(fault, failure);
            const auto count = requestCount(route);
            publications = 0;
            require(!wait(client, [&] { client.refresh(2, filter); }) && client.canRetry() &&
                    requestCount(route) == count + 2 && publications == 0 && client.books() == previous &&
                    client.page() == 0 && client.total() == 23 && client.catalogQuery().isEmpty(),
                    "U01 a second shrink or HTTP failure cannot replace the last usable page or loop");
        }
        mode(fault, "page_shrink");
        const auto count = requestCount(route);
        require(wait(client, [&] { client.refresh(1, filter); }) && requestCount(route) == count + 2 &&
                publications == 1 && client.page() == 0 && client.total() == 2 && client.catalogQuery() == filter &&
                model->rowCount() == 2 && model->idAt(0) == 4 && model->idAt(1) == 5 && !client.canRetry(),
                "U01 one corrected request keeps the search and collection, publishing only valid results");
        require(wait(client, [&] { client.refresh(2, "no matches"); }) && client.page() == 0 &&
                client.total() == 0 && model->rowCount() == 0 && requestCount(route) == count + 4,
                "U01 an empty result set has only page zero");

        const int limit = inCollection ? 500 : 200;
        const auto accepted = QString(limit - 2, 'x') + QStringLiteral("📚");
        require(client.searchLimit() == limit && wait(client, [&] { client.refresh(0, accepted); }) &&
                client.catalogQuery() == accepted, "U02 accept the exact UTF-16 limit");
        const auto searches = requestCount(route);
        require(!wait(client, [&] { client.refresh(0, accepted + 'x'); }) &&
                client.status().contains(QString::number(limit)) && !client.canRetry() &&
                client.catalogQuery() == accepted && requestCount(route) == searches,
                "U02 reject an extra UTF-16 unit without a request or a filter change");
        require(wait(client, [&] { client.refresh(); }) && client.catalogQuery().isEmpty(),
                "U02 clear a rejected search");
    }
    client.showDownloaded(true);
    const auto accepted = QString(498, 'x') + QStringLiteral("📚");
    client.searchDownloaded(accepted);
    require(client.localQuery() == accepted && client.searchLimit() == 500, "U02 accept 500 units in Downloads");
    client.searchDownloaded(accepted + 'x');
    require(client.localQuery() == accepted && client.status().contains("500") && !client.canRetry(),
            "U02 keep the local filter and report excess input");
    client.searchDownloaded({});
    require(client.localQuery().isEmpty() && client.status().isEmpty() && model->rowFor(1) == 0,
            "U02 clearing the local filter removes the warning and restores downloaded books");
    mode(fault, "");
}
