#include "catalog.h"

#include "bookorbit_session.h"
#include "book_merge_job.h"
#include "covers.h"
#include "device.h"
#include "download_record.h"
#include "download_registry.h"
#include <QPointer>
#include <QTimer>
#include <QUrlQuery>
#include <utility>

namespace {
QJsonObject catalogPayload(int page, const QString &query) {
    return {{"sort", QJsonArray{}},
            {"pagination", QJsonObject{{"page", page}, {"size", Catalog::pageSize}}},
            {"q", query}};
}

QString collectionRoute(int id, int page, const QString &query) {
    QUrlQuery params;
    params.addQueryItem("page", QString::number(page));
    params.addQueryItem("size", QString::number(Catalog::pageSize));
    params.addQueryItem("collapseSeries", "false");
    params.addQueryItem("q", QString::fromLatin1(QUrl::toPercentEncoding(query)));
    return "/api/v1/collections/" + QString::number(id) + "/books?" + params.toString(QUrl::FullyEncoded);
}

}

Catalog::Catalog(BookOrbitSession &session, DownloadRegistry &registry, CoverCache &covers)
    : session(session), registry(registry), covers(covers) {}

QSet<int> Catalog::visibleCoverIds() const {
    QSet<int> ids;
    auto keep = [&ids](const BrowsePage &page) {
        for (const auto value : page.items) {
            const auto id = value.toObject().value("id");
            if (positiveId(id)) ids.insert(id.toInt());
        }
    };
    keep(current);
    if (tab != CatalogTab) keep(catalogPage);
    if (tab != CollectionsTab) keep(collectionsPage);
    return ids;
}

void Catalog::clearNavigation() {
    cancelStartup();
    ++viewGeneration;
    ++detailGeneration;
    tab = DownloadsTab;
    current = catalogPage = collectionsPage = {};
    history.clear();
    collectionItems = {};
    collectionListLoaded = browseRequested = false;
    deferredTab = -1;
    detail = {};
    notice.clear();
    pending = {};
    emit browseSessionReset();
}

void Catalog::changeView(BrowseTab target, BrowsePage page, bool restore) {
    emit browseViewAboutToChange();
    ++viewGeneration;
    if (tab == CatalogTab) catalogPage = current;
    if (tab == CollectionsTab) collectionsPage = current;
    closeDetail();
    covers.stop();
    tab = target;
    current = std::move(page);
    pending = {};
    emit viewChanged();
    emit browseViewChanged(restore);
}

void Catalog::selectTab(int index) {
    if (index < DownloadsTab || index > CollectionsTab) return;
    if (registry.loading()) {
        deferredTab = index;
        return;
    }
    if (busy()) return;
    browseRequested = true;
    const bool same = index == tab;
    if (!same) {
        changeView(BrowseTab(index), index == CatalogTab ? catalogPage :
                   index == CollectionsTab ? collectionsPage : BrowsePage{});
    }
    if (localView()) {
        emit refreshRecents();
    } else if (collectionsView()) {
        if (same || !collectionListLoaded) loadCollections();
    } else if (same || !current.loaded) {
        refresh(current.page, current.query);
    }
}

void Catalog::showDownloaded(bool value) {
    if (registry.loading()) {
        deferredTab = value ? DownloadsTab : CatalogTab;
        return;
    }
    if (busy()) return;
    if (value) {
        if (localView() && detailVisible()) closeDetail();
        selectTab(DownloadsTab);
    } else {
        if (tab != CatalogTab) changeView(CatalogTab, catalogPage);
        refresh(current.page, current.query);
    }
}

void Catalog::showCollections() {
    if (busy()) return;
    if (!collectionsView()) {
        history.clear();
        changeView(CollectionsTab, {});
    }
    loadCollections();
}

void Catalog::showCollectionList() {
    if (busy() || collectionsView()) return;
    history.clear();
    changeView(CollectionsTab, {});
    if (!collectionListLoaded) loadCollections();
}

void Catalog::openCollection(int id, const QString &name, double catalogY, double detailY,
                             const QVariantMap &navigation) {
    if (busy() || id <= 0) return;
    if (detailVisible() && id == current.collection) {
        closeDetail();
        return;
    }
    if (detailVisible()) {
        if (history.size() == 16) history.removeFirst();
        history.append({tab, current, detail, notice, catalogY, detailY, navigation});
    } else {
        history.clear();
    }
    BrowsePage page;
    page.collection = id;
    page.name = name;
    changeView(CollectionsTab, std::move(page), false);
    refresh();
}

QVariantMap Catalog::backFromCollection() {
    if (busy() || history.isEmpty()) return {};
    const auto saved = history.takeLast();
    changeView(saved.tab, saved.page);
    detail = saved.detail;
    notice = saved.notice;
    emit detailChanged();
    return {{"query", current.query}, {"catalogY", saved.catalogY}, {"detailY", saved.detailY},
            {"navigation", saved.navigation}};
}

Catalog::Current Catalog::currentView() const {
    return [this, view = viewGeneration, account = registry.generation()] {
        return account == registry.generation() && view == viewGeneration;
    };
}

void Catalog::loadCollections() {
    browseRequested = true;
    const auto valid = currentView();
    if (!session.authenticated() && session.sessionStored()) {
        restoreSession([this, valid] {
            if (valid()) loadCollections();
        });
        return;
    }
    pending = CollectionsRequest{};
    emit started(uiMessage("loading_collections"), 0, 0);
    if (!session.authenticated()) {
        emit finished(uiMessage("sign_in_to_load_collections"), false, "collections");
        return;
    }
    request(Request::Collections, "/api/v1/collections", {}, [this, valid](const QJsonObject &response) {
        if (!valid()) return;
        QJsonArray parsed;
        QSet<int> seen;
        for (const auto value : response["items"].toArray()) {
            const auto collection = value.toObject();
            const auto id = collection["id"];
            if (!positiveId(id) || !collection["name"].isString() || !collection["bookCount"].isDouble() ||
                collection["bookCount"].toDouble() < 0 || seen.contains(id.toInt())) {
                emit finished(uiMessage("the_server_returned_an_invalid_collection_list"), false, "collections");
                return;
            }
            seen.insert(id.toInt());
            // BookOrbit 3.7 removed mediaType along with podcast collections.
            if (!collection.contains("mediaType") || collection["mediaType"] == "books") parsed.append(collection);
        }
        emit browseResultsAboutToChange(true, 0);
        collectionItems = std::move(parsed);
        collectionListLoaded = true;
        pending = {};
        emit catalogChanged();
        emit browseResultsChanged();
        emit finished({}, true, "collections");
    }, valid);
}

void Catalog::refresh(int targetPage, QString query) {
    if (busy() || targetPage < 0) return;
    if (query.size() > (current.collection ? extendedQueryLimit : catalogQueryLimit)) {
        // Keep the draft and the last usable page. Even a session refresh
        // would be unnecessary traffic for a query the server cannot accept.
        pending = {};
        emit started({}, 0, 0);
        emit finished(current.collection ? uiMessage("search_query_too_long").arg(extendedQueryLimit)
                                         : uiMessage("catalog_query_too_long"), false, "catalog");
        return;
    }
    if (localView() || collectionsView()) changeView(CatalogTab, catalogPage);
    browseRequested = true;
    const auto valid = currentView();
    if (!session.authenticated() && session.sessionStored()) {
        restoreSession([this, valid, targetPage, query] {
            if (valid()) refresh(targetPage, query);
        });
        return;
    }
    covers.stop();
    const PageRequest page{targetPage, std::move(query), current.collection};
    pending = page;
    emit started(uiMessage("loading_catalog"), 0, 0);
    if (!session.authenticated()) {
        emit finished(uiMessage("sign_in_to_the_server_first"), false, "catalog");
        return;
    }
    requestPage(page, valid, true);
}

void Catalog::requestPage(const PageRequest &page, const Current &valid, bool canCorrect) {
    const auto route = page.collection ? collectionRoute(page.collection, page.page, page.query)
                                       : QStringLiteral("/api/v1/books/query");
    request(page.collection ? Request::Read : Request::CatalogQuery, route, catalogPayload(page.page, page.query),
            [this, page, valid, canCorrect](const QJsonObject &response) {
        if (!valid()) return;
        const auto result = applyPage(response, page, false);
        if (canCorrect && result.lastPage >= 0) {
            // Keep the current view until the replacement arrives. A shrinking
            // catalog must not cause another automatic request on this retry.
            const PageRequest corrected{result.lastPage, page.query, page.collection};
            pending = corrected;
            requestPage(corrected, valid, false);
            return;
        }
        if (result.saved) pending = {};
        emit finished(result.message, result.saved, "catalog");
    }, valid);
}

Catalog::PageResult Catalog::applyPage(const QJsonObject &response, const PageRequest &page, bool background) {
    const auto array = response["items"].toArray();
    // QJsonValue::toInt rejects fractions, wrong types and out-of-range values.
    const int total = response["total"].toInt(-1);
    const auto invalid = uiMessage("the_server_returned_an_invalid_catalog");
    if (!response["items"].isArray() || total < 0 || response["page"].toInt(-1) != page.page ||
        response["size"].toInt(-1) != pageSize) return {invalid};
    const int last = total ? (total - 1) / pageSize : 0;
    if (page.page > last) return {invalid, false, array.isEmpty() ? last : -1};
    if (array.size() != qMin(pageSize, total - page.page * pageSize)) return {invalid};
    QJsonArray parsed;
    QSet<int> seen;
    for (const auto value : array) {
        const auto book = value.toObject();
        const int id = book["id"].toInt();
        if (id <= 0 || seen.contains(id) || !book["files"].isArray()) {
            return {uiMessage("invalid_book_record"), false};
        }
        seen.insert(id);
        parsed.append(selectBookFile(book));
    }
    covers.stop();
    bool saved = true;
    for (const auto value : std::as_const(parsed)) {
        const auto book = value.toObject();
        if (!registry.updateMetadata(book, DownloadRegistry::MetadataSource::Page).ok()) saved = false;
        if (book["hasCover"] == false) covers.remove(book["id"].toInt());
    }
    const bool sameQuery = page.query == current.query;
    emit browseResultsAboutToChange(sameQuery && page.page == current.page, sameQuery && page.page < current.page ? -1 : 0);
    current.loaded = true;
    current.items = std::move(parsed);
    current.page = page.page;
    current.total = total;
    current.query = page.query;
    emit pageChanged();
    emit browseResultsChanged();
    emit cleanupCovers();
    covers.fetch(current.items, !background);
    if (!saved) return {uiMessage("details_received_but_not_saved_for_offline_use"), false};
    return {current.items.isEmpty() ? uiMessage("no_books_found") : UiMessage{}, true};
}

void Catalog::showDetail(QJsonObject book, QJsonObject saved, bool preserveDownloadRetry) {
    if (busy() || !positiveId(book.value("id"))) return;
    if (saved.value("id") == book.value("id") && saved.value("detailed").toBool()) {
        auto files = book.value("files").toArray();
        if (localView()) {
            auto merged = saved.value("files").toArray();
            QSet<int> known;
            for (const auto file : std::as_const(merged)) known.insert(file.toObject().value("id").toInt());
            for (const auto file : std::as_const(files))
                if (!known.contains(file.toObject().value("id").toInt())) merged.append(file);
            files = std::move(merged);
        } else {
            DownloadRecord::applyRating(saved, book);
            saved["readStatus"] = book.value("readStatus");
            saved["readingProgress"] = book.value("readingProgress");
        }
        saved["files"] = files;
        saved["selectedFile"] = book.value("selectedFile");
        book = std::move(saved);
    }
    const auto generation = ++detailGeneration;
    detail = std::move(book);
    const bool fetch = session.authenticated() && !localView() && !preserveDownloadRetry;
    notice = detail.value("detailed").toBool() ? uiMessage("details_saved_on_this_device")
             : fetch ? UiMessage{} : uiMessage("full_details_not_loaded_yet");
    emit detailChanged();
    if (fetch && generation == detailGeneration) refreshDetail();
}

void Catalog::showSyncFile(QJsonObject book) {
    if (busy()) return;
    ++detailGeneration;
    detail = std::move(book);
    notice = uiMessage("details_saved_on_this_device");
    emit detailChanged();
}

void Catalog::closeDetail() {
    ++detailGeneration;
    detail = {};
    notice.clear();
    if (std::holds_alternative<DetailRequest>(pending)) pending = {};
    emit detailChanged();
}

bool Catalog::selectFile(int fileId) {
    if (busy() || !detailVisible()) return false;
    for (const auto file : detail.value("files").toArray()) {
        if (file.toObject().value("id").toInt() != fileId) continue;
        detail["selectedFile"] = file;
        return true;
    }
    return false;
}

void Catalog::refreshDetail() {
    if (busy() || !detailVisible()) return;
    if (!session.authenticated()) {
        notice = uiMessage("sign_in_to_load_full_details");
        emit detailChanged();
        return;
    }
    const int id = detail.value("id").toInt();
    const auto selected = detail.value("selectedFile").toObject().value("id");
    const auto generation = ++detailGeneration, account = registry.generation();
    const auto valid = [this, generation, account] {
        return account == registry.generation() && generation == detailGeneration;
    };
    pending = DetailRequest{generation};
    notice = uiMessage("loading_details");
    emit started({}, id, selected.toInt());
    emit detailChanged();
    request(Request::Book, "/api/v1/books/" + QString::number(id), {},
            [this, account, valid, id, selected](const QJsonObject &response) {
        if (account != registry.generation()) return;
        if (!valid()) {
            // Hardware Back may close the card while the foreground request is in flight.
            emit finished({}, true, "details");
            return;
        }
        if (response["id"].toInt() != id || !response["files"].isArray() || !response["authors"].isArray()) {
            emit finished(uiMessage("the_server_returned_invalid_book_details"), false, "details");
            return;
        }
        auto book = DownloadRecord::detailedBook(response);
        if (detail.contains("hasCover")) book["hasCover"] = detail.value("hasCover");
        book = selectBookFile(std::move(book));
        for (const auto file : book.value("files").toArray()) {
            if (file.toObject().value("id") == selected) book["selectedFile"] = file;
        }
        // The card can display the catalog percentage; each record retains its own when omitted.
        const auto result = registry.updateMetadata(book, DownloadRegistry::MetadataSource::Detail);
        if (!book.contains("readingProgress") && detail.contains("readingProgress"))
            book["readingProgress"] = detail.value("readingProgress");
        detail = std::move(book);
        notice = result.ok() ? UiMessage{} : uiMessage("details_received_but_not_saved_for_offline_use");
        pending = {};
        emit detailChanged();
        emit finished({}, true, "details");
    }, valid);
}

void Catalog::resolveMerge(int targetId, FileExecutor &executor, const Current &valid) {
    const int source = detail.value("id").toInt();
    const int file = detail.value("selectedFile").toObject().value("id").toInt();
    const auto operation = operationGeneration();
    auto *job = new BookMergeJob(session, executor, registry, this);
    job->current = valid;
    job->completed = [this, source, valid, operation](BookMergeJob::Result result) {
        if (operation != operationGeneration()) return;
        if (!valid()) {
            emit finished({}, true, "details");
            return;
        }
        if (!result.ok()) {
            if (result.unauthorized) emit unauthorized();
            emit finished(result.error, false, "details");
            return;
        }
        // A catalog-only card has no registry change to update its pages.
        if (detail.value("id").toInt() == source) {
            bookMoved(source, result.book);
            emit pageChanged();
        }
        pending = {};
        notice.clear();
        emit detailChanged();
        emit finished({}, true, "details");
    };
    job->start(source, targetId, file);
}

void Catalog::bookMoved(int fromId, const QJsonObject &book) {
    const auto target = book.value("id");
    const auto selected = book.value("selectedFile").toObject().value("id");
    auto replacement = book;
    replacement["files"] = bookFiles(book);
    const auto matches = [fromId, selected](const QJsonObject &item) {
        return item.value("id").toInt() == fromId &&
               item.value("selectedFile").toObject().value("id") == selected;
    };
    const auto patch = [&](BrowsePage &page) {
        int source = -1;
        bool hasTarget = false;
        for (int i = 0; i < page.items.size(); ++i) {
            const auto item = page.items.at(i).toObject();
            if (matches(item)) source = i;
            if (item.value("id") == target) hasTarget = true;
        }
        if (source < 0) return;
        if (hasTarget) {
            page.items.removeAt(source);
            if (page.total > 0) --page.total;
        } else {
            page.items[source] = replacement;
        }
    };
    patch(current);
    patch(catalogPage);
    patch(collectionsPage);
    for (auto &saved : history) {
        patch(saved.page);
        if (matches(saved.detail)) saved.detail = replacement;
    }
    if (matches(detail)) {
        detail = replacement;
        notice.clear();
    }
}

bool Catalog::updateProgress(int bookId, const std::function<QJsonObject(QJsonObject)> &update) {
    auto apply = [bookId, &update](BrowsePage &page) {
        for (int i = 0; i < page.items.size(); ++i) {
            const auto book = page.items.at(i).toObject();
            if (book["id"].toInt() == bookId) page.items[i] = update(book);
        }
    };
    apply(current);
    apply(catalogPage);
    apply(collectionsPage);
    for (auto &saved : history) {
        apply(saved.page);
        if (saved.detail.value("id").toInt() == bookId) saved.detail = update(saved.detail);
    }
    if (detail.value("id").toInt() != bookId) return false;
    detail = update(detail);
    return true;
}

bool Catalog::canRetry() const {
    if (const auto *page = std::get_if<PageRequest>(&pending))
        return !localView() && !collectionsView() && current.collection == page->collection;
    if (const auto *card = std::get_if<DetailRequest>(&pending))
        return detailVisible() && detailGeneration == card->generation;
    return std::holds_alternative<CollectionsRequest>(pending) && collectionsView();
}

bool Catalog::failDetail(const UiMessage &error) {
    if (!std::holds_alternative<DetailRequest>(pending) || !canRetry()) return false;
    notice = error;
    return true;
}

void Catalog::retry() {
    if (busy() || !canRetry()) return;
    const auto command = pending;
    if (const auto *page = std::get_if<PageRequest>(&command)) refresh(page->page, page->query);
    else if (std::holds_alternative<DetailRequest>(command)) refreshDetail();
    else loadCollections();
}

void Catalog::registryReady(bool startup) {
    if (deferredTab >= 0) {
        const int chosen = std::exchange(deferredTab, -1);
        browseRequested = true;
        if (chosen == DownloadsTab) {
            // The snapshot owner already refreshes recents once after this notification.
            tab = DownloadsTab;
            emit catalogChanged();
        } else if (!networkConnected()) {
            changeView(BrowseTab(chosen), {});
        } else {
            selectTab(chosen);
        }
    } else if (startup && !browseRequested) {
        tab = registry.hasRecords() ? DownloadsTab : CatalogTab;
        emit catalogChanged();
    }
    // Let an explicit action waiting for the same snapshot run first.
    if (startupPending) QTimer::singleShot(0, this, &Catalog::loadStartupCatalog);
}

void Catalog::sessionRestored() {
    startupPending = true;
    loadStartupCatalog();
}

void Catalog::cancelStartup() {
    ++startupGeneration;
    startupPending = false;
}

void Catalog::loadStartupCatalog() {
    if (!startupPending || registry.loading()) return;
    startupPending = false;
    if (busy() || browseRequested || tab != CatalogTab || current.loaded || registry.hasRecords() ||
        !session.authenticated()) return;

    const PageRequest first{0, {}, 0};
    const auto run = ++startupGeneration, account = registry.generation(), revision = session.revision();
    const auto report = [this, first, run, account, operation = operationGeneration()](const UiMessage &message) {
        if (run != startupGeneration || account != registry.generation() || operation != operationGeneration() || busy()) return;
        if (session.authenticated()) { pending = first; }
        else { pending = {}; }
        emit startupFailed(message);
    };
    if (!networkConnected()) {
        report(uiMessage("wi_fi_is_disconnected_connect_to_a_network_and_try_again"));
        return;
    }
    // Background browsing never raises a Wi-Fi dialog or takes the UI operation lock.
    session.jsonRequest("/api/v1/books/query", catalogPayload(0, {}), false, BookOrbitSession::JsonShape::Object,
        [this, guard = QPointer<Catalog>(this), run, account, revision, report, first](const BookOrbitSession::JsonResult &result) {
            if (!guard || run != startupGeneration || account != registry.generation() || revision != session.revision() ||
                browseRequested || tab != CatalogTab || current.loaded) return;
            if (!result.ok()) {
                if (result.httpStatus == 401) emit unauthorized();
                if (guard) report(result.message);
                return;
            }
            const auto page = applyPage(result.object, first, true);
            if (!page.saved) report(page.message);
        });
}
