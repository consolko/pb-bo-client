#include "library_projection.h"
#include "client.h"
#include <algorithm>
#include <utility>

namespace {
QString syncGroupKey(const QString &id,const QJsonObject &record) {
    const auto book=record["book"].toObject();
    return positiveId(book["id"]) ? "book:"+QString::number(book["id"].toInt()) : "file:"+id;
}
}

QString authorNames(const QJsonArray &authors) {
    QStringList names;
    for (const auto value : authors) names << (value.isObject() ? value.toObject()["name"].toString() : value.toString());
    return names.join(", ");
}
LibraryProjection::LibraryProjection(Client &client)
    : QObject(&client), source(client), libraryModel(this), syncRows(this), syncView(this) {
    syncView.setSourceModel(&syncRows);
    connect(&libraryModel,&QAbstractItemModel::modelAboutToBeReset,this,[this] { if (preservingLibraryAnchor) emit libraryAboutToReset(); });
    connect(&libraryModel,&QAbstractItemModel::modelReset,this,[this] { if (preservingLibraryAnchor) emit libraryReset(); });
}

void LibraryProjection::setFileSnapshot(const QHash<int,QString> &files) {
    libraryFiles=files;
    syncFiles=files;
}

void LibraryProjection::forgetFile(int fileId) {
    libraryFiles.remove(fileId);
    syncFiles.remove(fileId);
}

bool LibraryProjection::updateFile(int fileId,const QString &path) {
    const bool changed=(libraryFiles.contains(fileId) && libraryFiles.value(fileId)!=path) ||
                       (syncFiles.contains(fileId) && syncFiles.value(fileId)!=path);
    libraryFiles[fileId]=path;
    syncFiles[fileId]=path;
    return changed;
}

void LibraryProjection::invalidateOrder() {
    libraryOrderDirty=true;
    invalidateLibrary(false);
}

#ifdef BOOKORBIT_TEST_HTTP
void LibraryProjection::addModelCounters(PresentationWork &work) const {
    work.modelLookups=libraryModel.lookups; work.modelIndexVisits=libraryModel.indexVisits;
    work.modelSequenceVisits=libraryModel.sequenceVisits; work.modelSnapshots=libraryModel.snapshots;
}
void LibraryProjection::resetModelCounters() {
    libraryModel.lookups=libraryModel.indexVisits=libraryModel.sequenceVisits=libraryModel.snapshots=0;
}
#endif

void LibraryProjection::invalidateLibrary(bool data) {
    libraryDirty = libraryDirty || data;
    libraryOrderDirty = libraryOrderDirty || data;
    libraryFilterDirty = true;
    libraryPending = true;
}

void LibraryProjection::invalidateSync() {
    syncDirty = true;
    syncPending = true;
}

void LibraryProjection::publish() {
    // Preparing a model from a getter does not acknowledge a notification owed to observers.
    const bool library=std::exchange(libraryPending,false);
    const bool sync=std::exchange(syncPending,false);
    if (library && modelObserved) ensureLibrary();
    if (sync && syncObserved) syncSummary();
    if (library) emit libraryChanged();
    if (sync) emit syncSummaryChanged();
}

QVariantMap LibraryProjection::recentBook() {
    if (!source.libraryQuery.isEmpty() || !source.nativeRecents.available) return {};
    ensureLibrary();
    return libraryRecent;
}

QVariantList LibraryProjection::books() {
    ensureLibrary();
    return libraryModel.snapshot();
}
QAbstractItemModel *LibraryProjection::bookModel() { ensureLibrary(); modelObserved=true; return &libraryModel; }

QVariantList LibraryProjection::syncBooks() {
    syncSummary();
#ifdef BOOKORBIT_TEST_HTTP
    ++source.presentationCounters.syncSnapshots;
#endif
    SyncProxy all; all.setSourceModel(&syncRows); QVariantList result;
    for (int i=0;i<all.rowCount();++i) result.append(syncRows.get(all.index(i,0).data(SyncModel::Key).toString()));
    return result;
}
QAbstractItemModel *LibraryProjection::syncModel() { syncObserved=true; syncSummary(); return &syncView; }
bool LibraryProjection::setSyncFilter(const QString &value) {
    if (value==syncFilter() || !QStringList{"all","waiting","attention","synced"}.contains(value)) return false;
    syncView.setFilter(value);
    return true;
}
QVariantMap LibraryProjection::syncBookDetails(const QString &key) { syncSummary(); return syncRows.get(key); }

void LibraryProjection::invalidateSyncBook(int bookId) {
    if (bookId>0) changedSyncGroups.insert("book:"+QString::number(bookId));
    for (const auto &id:source.registry.index().value(bookId)) changedSyncGroups.insert(syncGroupKey(id,source.registry.record(id)));
    changedUnsupported.insert(bookId); syncPending=true;
}
QVariantMap LibraryProjection::syncGroup(const QString &key) {
    const auto ids=key.startsWith("book:") ? source.registry.index().value(key.mid(5).toInt()) : QStringList{key.mid(5)};
    QVariantMap entry; QVariantList variants;
    for (const auto &id:ids) {
        const auto record=source.registry.record(id);
        if (record.isEmpty() || syncGroupKey(id,record)!=key || !syncFormat(record["format"].toString("epub"))) continue;
        const auto book=record["book"].toObject(); const auto file=source.syncFileStatus(id,readerProfile(),&syncFiles);
        if (entry.isEmpty()) entry={{"key",key},{"title",book["title"].toString(QCoreApplication::translate("BookOrbit", "Untitled"))},
            {"author",authorNames(book["authors"].toArray())},{"state","synced"},{"label",QCoreApplication::translate("BookOrbit", "Synced")}};
        variants.append(file);
        if (syncStateRank(file["state"].toString())<=syncStateRank(entry["state"].toString())) {
            entry["state"]=file["state"]; entry["label"]=file["label"];
        }
    }
    if (!entry.isEmpty()) {
        entry["files"]=variants; const auto state=entry["state"].toString();
        entry["group"]=state=="synced" ? "synced" : (state=="unknown" || state=="network") ? "waiting" : "attention";
    }
    return entry;
}
QVariantMap LibraryProjection::syncSummary() {
    if (!syncDirty && changedSyncGroups.isEmpty() && changedUnsupported.isEmpty()) return cachedSyncSummary;
    if (syncDirty) {
#ifdef BOOKORBIT_TEST_HTTP
        ++source.presentationCounters.syncBuilds; ++source.presentationCounters.syncSorts;
#endif
        QList<QVariantMap> groups; syncFiles.clear(); QSet<QString> keys;
        for (auto it=source.registry.records().begin();it!=source.registry.records().end();++it) keys.insert(syncGroupKey(it.key(),it.value().toObject()));
        cachedSyncSummary={{"total",0},{"synced",0},{"waiting",0},{"attention",0},{"unsupported",0}};
        for (const auto &key:keys) {
            const auto group=syncGroup(key); if (group.isEmpty()) continue;
            groups.append(group); const auto name=group.value("group").toString();
            cachedSyncSummary[name]=cachedSyncSummary.value(name).toInt()+1;
        }
        syncRows.replace(groups);
        QSet<int> supported; unsupportedBooks.clear();
        for (const auto value:source.registry.records()) {
            const auto record=value.toObject(); const int id=record["book"].toObject()["id"].toInt();
            if (syncFormat(record["format"].toString("epub"))) supported.insert(id); else unsupportedBooks.insert(id);
        }
        unsupportedBooks.subtract(supported);
        syncDirty=false; changedSyncGroups.clear(); changedUnsupported.clear();
    } else if (!changedSyncGroups.isEmpty() || !changedUnsupported.isEmpty()) {
        for (const auto &key:std::exchange(changedSyncGroups,{})) {
#ifdef BOOKORBIT_TEST_HTTP
            ++source.presentationCounters.syncReconciliations;
#endif
            const auto old=syncRows.get(key),next=syncGroup(key);
            if (old==next) continue;
#ifdef BOOKORBIT_TEST_HTTP
            ++source.presentationCounters.syncUpdates;
#endif
            auto count=[this](const QVariantMap &group,int delta) {
                if (group.isEmpty()) return;
                const auto name=group.value("group").toString(); cachedSyncSummary[name]=cachedSyncSummary.value(name).toInt()+delta;
            };
            count(old,-1); count(next,1); syncRows.put(key,next);
        }
        for (int bookId:std::exchange(changedUnsupported,{})) {
            bool supported=false,unsupported=false;
            for (const auto &id:source.registry.index().value(bookId)) {
                const auto record=source.registry.record(id);
                if (record["book"].toObject()["id"].toInt()!=bookId) continue;
                if (syncFormat(record["format"].toString("epub"))) supported=true; else unsupported=true;
            }
            if (unsupported && !supported) unsupportedBooks.insert(bookId); else unsupportedBooks.remove(bookId);
        }
    }
    cachedSyncSummary["total"]=syncRows.rowCount(); cachedSyncSummary["unsupported"]=unsupportedBooks.size();
    return cachedSyncSummary;
}

void LibraryProjection::invalidateBook(int bookId,bool sync) {
    changedBooks.insert(bookId); libraryPending=true;
    if (sync) invalidateSyncBook(bookId);
}

LibraryProjection::LibraryRow LibraryProjection::libraryRow(QJsonObject book) {
    book=source.selectBookFile(book,&libraryFiles);
    const auto recent=source.recentFile(book,&libraryFiles);
    book["nativeOpenTime"]=recent["nativeOpenTime"];
    const auto search=(book["title"].toString()+"\n"+authorNames(book["authors"].toArray())+"\n"+book["seriesName"].toString())
        .normalized(QString::NormalizationForm_KC).toCaseFolded();
    return {book,source.bookSummary(book,&libraryFiles),source.nativeRecents.available && recent["nativeOpenTime"].toDouble()>0 ? source.bookSummary(recent,&libraryFiles) : QVariantMap{},search};
}

bool LibraryProjection::libraryLess(const LibraryRow &left,const LibraryRow &right) const {
    const auto &a=left.book,&b=right.book;
    if (source.librarySort=="recent" && source.nativeRecents.available) {
        const double l=a["nativeOpenTime"].toDouble(),r=b["nativeOpenTime"].toDouble();
        if (l!=r) return l>r;
    }
    if (source.librarySort=="author") {
        const int cmp=QString::localeAwareCompare(left.summary["author"].toString(),right.summary["author"].toString());
        if (cmp) return cmp<0;
    }
    const int cmp=QString::localeAwareCompare(a["title"].toString(),b["title"].toString());
    return cmp ? cmp<0 : a["id"].toInt()<b["id"].toInt();
}
bool LibraryProjection::libraryMatches(const LibraryRow &row) const {
    return !source.catalog.localView() || source.libraryQuery.isEmpty() || row.search.contains(source.libraryQuery.normalized(QString::NormalizationForm_KC).toCaseFolded());
}
void LibraryProjection::indexLibrary() {
#ifdef BOOKORBIT_TEST_HTTP
    ++source.presentationCounters.indexBuilds; source.presentationCounters.indexVisits+=libraryRows.size();
#endif
    libraryIndex.clear();
    for (int i=0;i<libraryRows.size();++i) libraryIndex[libraryRows[i].book["id"].toInt()]=i;
}
void LibraryProjection::updateRecent() {
#ifdef BOOKORBIT_TEST_HTTP
    ++source.presentationCounters.recentPasses; source.presentationCounters.recentVisits+=libraryRows.size();
#endif
    int latest=-1;
    for (int i=0;i<libraryRows.size();++i) {
        if (libraryRows[i].recent.isEmpty()) continue;
        const auto &a=libraryRows[i].book;
        if (latest<0) { latest=i; continue; }
        const auto &b=libraryRows[latest].book;
        const int title=QString::localeAwareCompare(a["title"].toString(),b["title"].toString());
        if (a["nativeOpenTime"].toDouble()>b["nativeOpenTime"].toDouble() ||
            (a["nativeOpenTime"]==b["nativeOpenTime"] && (title<0 || (a["title"]==b["title"] && a["id"].toInt()<b["id"].toInt())))) latest=i;
    }
    libraryRecent=latest<0 ? QVariantMap{} : libraryRows[latest].recent;
}

void LibraryProjection::ensureLibrary() {
    if (!libraryDirty && !libraryOrderDirty && !libraryFilterDirty && changedBooks.isEmpty()) return;
    const bool reset=libraryDirty;
    if (libraryDirty) {
#ifdef BOOKORBIT_TEST_HTTP
        ++source.presentationCounters.libraryBuilds;
#endif
        libraryFiles.clear(); libraryRows.clear();
        if (source.catalog.localView()) {
            for (auto it=source.registry.index().begin();it!=source.registry.index().end();++it) {
                const auto book=source.localBook(it.key());
                if (!book.isEmpty()) libraryRows.append(libraryRow(book));
            }
        } else for (const auto &book:source.catalog.items()) libraryRows.append(libraryRow(book.toObject()));
        changedBooks.clear(); libraryDirty=false; libraryOrderDirty=true;
    }
    if (libraryOrderDirty) {
        if (source.catalog.localView()) {
#ifdef BOOKORBIT_TEST_HTTP
            ++source.presentationCounters.librarySorts;
#endif
            std::sort(libraryRows.begin(),libraryRows.end(),[this](const LibraryRow &a,const LibraryRow &b) { return libraryLess(a,b); });
        }
        indexLibrary(); libraryOrderDirty=false; libraryFilterDirty=true;
    }
    const auto changed=std::exchange(changedBooks,{});
    QHash<int,LibraryRow> replacements;
    QSet<int> structural,removed;
    bool recentDirty=reset;
    for (int id:changed) {
        QJsonObject book;
        if (source.catalog.localView()) book=source.localBook(id);
        else for (const auto &value:source.catalog.items()) if (value.toObject()["id"].toInt()==id) { book=value.toObject(); break; }
        const int old=libraryIndex.value(id,-1);
        if (book.isEmpty()) {
            if (old>=0) { structural.insert(id); removed.insert(id); recentDirty=recentDirty || !libraryRows[old].recent.isEmpty(); }
            continue;
        }
        auto row=libraryRow(book);
#ifdef BOOKORBIT_TEST_HTTP
        ++source.presentationCounters.bookUpdates;
#endif
        const bool moved=old<0 || (source.catalog.localView() && (libraryLess(row,libraryRows[old]) || libraryLess(libraryRows[old],row)));
        const bool history=old<0 || row.book["nativeOpenTime"]!=libraryRows[old].book["nativeOpenTime"] ||
            row.book["title"]!=libraryRows[old].book["title"] || row.recent.isEmpty()!=libraryRows[old].recent.isEmpty();
        recentDirty=recentDirty || history;
        if (!history && libraryRecent.value("bookId").toInt()==id) libraryRecent=row.recent;
        if (moved || (old>=0 && libraryMatches(row)!=libraryMatches(libraryRows[old]))) structural.insert(id);
        if (moved) replacements.insert(id,std::move(row));
        else libraryRows[old]=std::move(row);
    }
    if (!replacements.isEmpty() || !removed.isEmpty()) {
        QList<LibraryRow> kept,added;
        kept.reserve(libraryRows.size());
        for (const auto &row:libraryRows) {
            const int id=row.book["id"].toInt();
            if (!replacements.contains(id) && !removed.contains(id)) kept.append(row);
        }
        for (auto it=replacements.cbegin();it!=replacements.cend();++it) added.append(it.value());
        if (source.catalog.localView()) {
            std::sort(added.begin(),added.end(),[this](const LibraryRow &a,const LibraryRow &b) { return libraryLess(a,b); });
            libraryRows.clear(); libraryRows.reserve(kept.size()+added.size());
            std::merge(kept.begin(),kept.end(),added.begin(),added.end(),std::back_inserter(libraryRows),
                [this](const LibraryRow &a,const LibraryRow &b) { return libraryLess(a,b); });
        } else {
            libraryRows=std::move(kept); libraryRows.append(added);
        }
        indexLibrary();
    }
    if (!libraryFilterDirty && structural.isEmpty()) {
        for (int id:changed) {
            const int at=libraryIndex.value(id,-1),visible=libraryModel.rowFor(id);
            if (at>=0 && visible>=0) libraryModel.update(visible,libraryRows[at].summary);
        }
    } else if (!libraryFilterDirty && structural.size()==1) {
        const int id=*structural.begin(),at=libraryIndex.value(id,-1),visible=libraryModel.rowFor(id);
        if (at<0 || !libraryMatches(libraryRows[at])) { if (visible>=0) libraryModel.remove(visible); }
        else {
            int target=0;
            for (int i=0;i<at;++i) if (libraryMatches(libraryRows[i])) ++target;
            if (visible<0) libraryModel.insert(target,libraryRows[at].summary);
            else { libraryModel.move(visible,target); libraryModel.update(target,libraryRows[at].summary); }
        }
        for (int other:changed-structural) {
            const int row=libraryModel.rowFor(other),index=libraryIndex.value(other,-1);
            if (row>=0 && index>=0) libraryModel.update(row,libraryRows[index].summary);
        }
    } else {
        QVariantList visible;
        for (const auto &row:libraryRows) if (libraryMatches(row)) visible.append(row.summary);
        libraryFilterDirty=false; preservingLibraryAnchor=source.catalog.localView() && !reset;
        libraryModel.replace(visible,reset); preservingLibraryAnchor=false;
    }
    if (recentDirty) updateRecent();
}

QJsonArray LibraryProjection::visibleItems(bool applyQuery) {
    ensureLibrary(); QJsonArray result;
    if (!applyQuery) for (const auto &row:libraryRows) result.append(row.book);
    else for (const auto &value:libraryModel.snapshot()) {
        const int row=libraryIndex.value(value.toMap().value("bookId").toInt(),-1);
        if (row>=0) result.append(libraryRows[row].book);
    }
    return result;
}

void LibraryProjection::recordChanged(const QString &id,const QJsonObject &before,const QJsonObject &after) {
    const int oldBook=libraryBookId(before), newBook=libraryBookId(after);
    invalidateBook(oldBook);
    if (newBook!=oldBook) invalidateBook(newBook);
    changedSyncGroups.insert(syncGroupKey(id,before)); changedSyncGroups.insert(syncGroupKey(id,after));
    changedUnsupported.insert(before["book"].toObject()["id"].toInt());
    changedUnsupported.insert(after["book"].toObject()["id"].toInt());
}
