// Regression checks use the real Client and QML, but never a native reader.
#include "client.h"
#include "device.h"
#include "download_registry.h"
#include "file_work.h"
#include "progress.h"
#include "sync_decision.h"
#include "check_wait.h"
#include "worker_gate.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QImageReader>
#include <QEventLoop>
#include <QTimer>
#include <QSemaphore>
#include <QCryptographicHash>
#include <QJSValue>
#include <QUuid>
#include <QElapsedTimer>
#include <QQuickWindow>
#include <QQuickItem>
#include <QKeyEvent>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <sys/resource.h>

#ifdef BOOKORBIT_STORAGE_CHECK
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
enum class StorageFailure { None,JournalFile,JournalDirectory,BookFile,Rename,BookDirectory,RecordFile,RecordDirectory,ProgressDirectory,OldUnlink,JournalUnlink };
static StorageFailure storageFailure=StorageFailure::None;
static QString storageScope,storageOld;
static std::atomic<int> storageFaults{0};
static std::atomic_bool holdRecord{false},recordEntered{false},releaseRecord{false};
extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd) {
    const auto path=QFileInfo("/proc/self/fd/"+QString::number(fd)).symLinkTarget();
    struct stat info{}; if (::fstat(fd,&info)!=0) return -1;
    const bool directory=S_ISDIR(info.st_mode);
    if (!directory && path.startsWith(storageScope+"/records/") && holdRecord.exchange(false)) {
        recordEntered=true;
        while (!releaseRecord.load()) QThread::msleep(1);
    }
    const bool journalExists=!QDir(storageScope+"/transfers").entryList({"*.json"}).isEmpty();
    bool fail=(!directory && storageFailure==StorageFailure::JournalFile && path.startsWith(storageScope+"/transfers/")) ||
        (directory && storageFailure==StorageFailure::JournalDirectory && path==storageScope+"/transfers" && journalExists) ||
        (!directory && storageFailure==StorageFailure::BookFile && QFileInfo(path).absolutePath()==storageScope) ||
        (!directory && storageFailure==StorageFailure::RecordFile && path.startsWith(storageScope+"/records/"));
    if (directory && storageFailure==StorageFailure::BookDirectory && path==storageScope &&
        QDir(storageScope).entryList({"101-*.epub"}).size()>=2) fail=true;
    if (directory && storageFailure==StorageFailure::RecordDirectory && path==storageScope+"/records") {
        QFile record(storageScope+"/records/101.json");
        if (record.open(QIODevice::ReadOnly)) fail=QJsonDocument::fromJson(record.readAll()).object()["filename"].toString()!=QFileInfo(storageOld).fileName();
    }
    if (directory && storageFailure==StorageFailure::ProgressDirectory && path==storageScope+"/records") fail=true;
    if (fail) { ++storageFaults; errno=EIO; return -1; }
    return __real_fsync(fd);
}
extern "C" int __real_rename(const char *source,const char *destination);
extern "C" int __wrap_rename(const char *source,const char *destination) {
    if (storageFailure==StorageFailure::Rename && QFile::decodeName(source).endsWith(".part")) { ++storageFaults; errno=EIO; return -1; }
    return __real_rename(source,destination);
}
extern "C" int __real_unlink(const char *path);
extern "C" int __wrap_unlink(const char *path) {
    const auto name=QFile::decodeName(path);
    if ((storageFailure==StorageFailure::OldUnlink && name==storageOld) ||
        (storageFailure==StorageFailure::JournalUnlink && name.startsWith(storageScope+"/transfers/"))) {
        ++storageFaults; errno=EACCES; return -1;
    }
    return __real_unlink(path);
}
#endif

QString position;
QString profile="default";
bool indexed=true;
bool opened=false;
static ReaderFileState nativeState=ReaderFileState::Closed;
static bool nativeCompleted=false;
static int nativeAttempts=0;
enum class ReaderFailure { None, BeforeSave, AfterSave };
static ReaderFailure readerFailure = ReaderFailure::None;
static UiMessage nativeRejection;
static bool online = true;
ReaderRecents history;
bool connectNetwork() { return online; }
bool networkConnected() { return online; }
QString readerProfile() { return profile; }
bool readerPosition(const QString &,QString *value,bool *completed) {
    *value=position;
    if (completed) *completed=nativeCompleted;
    return true;
}
ReaderFileState readerFileState(const QString &) { return nativeState; }
std::function<ReaderRecents(const FileCancellation &)> readerRecentsTask(const QStringList &,const QString &profile) {
    auto snapshot=history; snapshot.profile=profile;
    return [snapshot](const FileCancellation &) { return snapshot; };
}
bool readerBookIndexed(const QString &) { return indexed; }
void scanBook(const QString &) {}
bool openReader(const QString &) { opened=true; return true; }
UiMessage saveReaderPosition(const QString &,const QString &expected,const PreparedReaderPosition &prepared,const QString &expectedProfile) {
    ++nativeAttempts;
    if (!nativeRejection.isEmpty()) return nativeRejection;
    if (readerFailure == ReaderFailure::BeforeSave) return uiMessage("could_not_confirm_that_the_position_was_saved_retry_sync");
    if (expected!=position || expectedProfile!=profile) return uiMessage("the_reader_position_or_profile_has_changed_retry_sync");
    if (!prepared.coordinate || prepared.native.isEmpty()) return uiMessage("the_position_does_not_match_this_book");
    if (!prepared.estimate) return uiMessage("the_position_was_recognized_but_the_book_percentage_could_not_be_b70578");
    position=prepared.native;
    if (readerFailure == ReaderFailure::AfterSave) return uiMessage("could_not_confirm_that_the_position_was_saved_retry_sync");
    return {};
}

void require(bool condition,const char *label) {
    std::printf("%s: %s\n",condition ? "PASS" : "FAIL",label);
    std::fflush(stdout);
    if (!condition) std::exit(1);
}
static QObject *viewModel(QQuickItem *view) {
    const auto model=view->property("model");
    return model.metaType()==QMetaType::fromType<QJSValue>() ? model.value<QJSValue>().toQObject() : model.value<QObject *>();
}
QByteArray bytes(const QString &path) {
    QFile file(path); require(file.open(QIODevice::ReadOnly),"read fixture"); return file.readAll();
}
void mode(const QString &path,const QByteArray &value) {
    QFile file(path); require(file.open(QIODevice::WriteOnly) && file.write(value)==value.size(),"set fixture mode");
}
bool wait(Client &client,const std::function<void()> &action) {
    bool completed=false;
    const bool result=waitForClient(client,action,&completed);
    require(completed,"client operation completed");
    return result;
}
bool until(const std::function<bool()> &predicate) {
    QEventLoop loop; QTimer poll;
    QObject::connect(&poll,&QTimer::timeout,&loop,[&] { if (predicate()) loop.quit(); });
    poll.start(10); QTimer::singleShot(10000,&loop,&QEventLoop::quit);
    if (!predicate()) loop.exec();
    return predicate();
}
int progressPuts(const QString &root) {
    return QJsonDocument::fromJson(bytes(root+"/requests.json")).object()["PUT /api/v1/reading-progress"].toInt();
}
static bool waitForMarker(const QString &fault, const QByteArray &marker) {
    return until([&] {
        QFile file(fault);
        return file.open(QIODevice::ReadOnly) && file.readAll() == marker;
    });
}

class ControlsClient : public Client {
    Q_OBJECT
    Q_PROPERTY(QVariantList conflictPositions READ choices NOTIFY previewChanged)
    Q_PROPERTY(int conflictRevision READ revision NOTIFY previewChanged)
public:
    ControlsClient(const QUrl &endpoint, const QString &data) : Client(endpoint, data) {
        connect(this, &Client::conflictChanged, this, &ControlsClient::previewChanged);
    }
    mutable QStringList listings;
    QStringList children{"books"};
    Q_INVOKABLE QVariantList directories(const QString &path) const {
        listings.append(path);
        QVariantList result;
        if (path == property("storageRoot").toString())
            for (const auto &name : children)
                result.append(QVariantMap{{"name", name}, {"path", path + "/" + name}});
        return result;
    }
    bool remoteFirst=false, empty=false, disableReader=false;
    int changes=0;
    int revision() const { return conflictRevision() + changes; }
    QVariantList choices() const {
        if (empty) return {};
        QVariantList rows = Client::conflictPositions();
        if (rows.size()==2 && rows.first().toMap()["local"].toBool()==remoteFirst)
            rows.swapItemsAt(0,1);
        if (disableReader) for (auto &row : rows) {
            auto fields=row.toMap();
            if (fields["local"].toBool()) { fields["canUse"]=false; row=fields; }
        }
        return rows;
    }
    void advanceRevision() { ++changes; emit previewChanged(); }
signals:
    void previewChanged();
};

static void controlRegressions(const QUrl &endpoint,const QString &root,const QString &fault) {
    const auto data=root+"/controls";
    ControlsClient client(endpoint,data);
    require(waitForLibrary(client),"control fixture loaded");
    profile="default"; position.clear(); indexed=true;
    mode(fault,"completed_without_progress");
    require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }),"control account login");
    require(wait(client,[&] { client.download(0); }),"control fixture downloads the test book");
    require(waitForMaintenance(client),"control fixture download settles");
    mode(fault,"");
    const QString other="https://reader.invalid";
    require(client.configure(other,"other") && waitForLibrary(client) &&
            client.configure(endpoint.toString(),"demo") && waitForLibrary(client),"two distinct saved accounts");
    client.resetPresentationWork();

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("client",&client);
    engine.rootContext()->setContextProperty("screenWidth",600);
    engine.rootContext()->setContextProperty("screenHeight",800);
    engine.load(QUrl("qrc:/Main.qml"));
    auto window=qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
    require(window,"real control window loaded");
    std::function<QQuickItem *(QQuickItem *, const QString &)> find =
        [&](QQuickItem *parent,const QString &name) -> QQuickItem * {
        if (parent->objectName()==name) return parent;
        for (auto child:parent->childItems()) if (auto hit=find(child,name)) return hit;
        return nullptr;
    };
    auto item=[&](const char *name) { return find(window->contentItem(),QString::fromLatin1(name)); };
    auto click=[&](const char *name) {
        auto button=item(name);
        require(button && button->isVisible() && button->isEnabled(),name);
        button->forceActiveFocus();
        QKeyEvent press(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier), release(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
        QCoreApplication::sendEvent(window,&press);
        QCoreApplication::sendEvent(window,&release);
        QCoreApplication::processEvents();
    };
    QCoreApplication::processEvents();
    require(QMetaObject::invokeMethod(window,"editConnection"),"open settings");
    require(client.listings.isEmpty(),"startup and settings never enumerate folders");
    require(!item("syncList") && !item("syncDetails") && !client.presentationWork().syncBuilds,
            "startup and settings leave the synchronization list unbuilt");
    click("chooseFolder");
    const QString top=client.property("storageRoot").toString();
    require(!top.isEmpty() && client.listings==QStringList{top},"opening the folder chooser enumerates root once");
    require(until([&] { return item("folder-books"); }),"initial directory delegate created");
    click("folder-books");
    require(client.listings==QStringList{top,top+"/books"},"entering a child enumerates only that child");
    const auto missing="absent-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto missingButton=("folder-"+missing).toUtf8();
    client.children.append(missing);
    click("parentFolder");
    require(client.listings==QStringList{top,top+"/books",top} && until([&] { return item(missingButton.constData()); }),
            "parent is refreshed and displays a new directory");
    const auto previousFolder=client.downloadDirectory();
    click(missingButton.constData());
    click("confirmFolder");
    require(window->property("browsingFolders").toBool() && client.feedback()["result"]=="error",
            "confirming an unavailable directory reports failure and keeps chooser open");
    click("cancelFolder");
    require(client.listings.size()==4 && client.downloadDirectory()==previousFolder &&
            !QFile::exists(data+"/preferences.json"),"cancel leaves folder preferences untouched");
    click("chooseFolder"); click("cancelFolder");
    require(client.listings==QStringList{top,top+"/books",top,top+"/"+missing,top+"/"+missing},"reopening lists the current folder exactly once");

    require(wait(client,[&] { client.restoreSession(); }),"initial account restores its own session");
    require(until([&] { return !client.coverUrl(1).isEmpty(); }),"initial account has a cached cover");
    if (!window->property("settings").toBool())
        require(QMetaObject::invokeMethod(window,"editConnection"),"return to settings");
    QCoreApplication::processEvents();
    auto nextOption=[&](QQuickItem *selector) {
        selector->forceActiveFocus();
        QKeyEvent press(QEvent::KeyPress,Qt::Key_Down,Qt::NoModifier);
        QKeyEvent release(QEvent::KeyRelease,Qt::Key_Down,Qt::NoModifier);
        QCoreApplication::sendEvent(window,&press); QCoreApplication::sendEvent(window,&release);
        QCoreApplication::processEvents();
    };
    const QString preferences=data+"/preferences.json";
    const QString updates=data+"/update/preferences.json";
    const QJsonObject extra{{"future",QJsonArray{1,QJsonValue::Null}}};
    require(writeObject(preferences,{{"extra",extra}}) && writeObject(updates,{{"automatic",false}}),
            "seed independent shared and update preferences");
    const auto oldUpdates=bytes(updates);
    auto language=item("languageSelector");
    require(language && client.setLanguage("en") && language->property("currentIndex")==1,
            "saved language is selected on the settings page");
    for (bool enabled:{false,true}) {
        client.setLocalSort("author");
        require(client.localSort()=="author","save a non-default book order");
        require(client.setDiagnosticLogging(enabled) && QFile::rename(preferences,preferences+".bak") &&
                QDir().mkdir(preferences),"force a preferences write failure");
        nextOption(language);
        require(client.feedback()["result"]=="error" && client.language()=="en" &&
                language->property("currentIndex")==1 && language->property("currentText")=="English",
                "failed language change restores the visible selection");
        client.setLocalSort("title");
        require(client.feedback()["result"]=="error" && client.localSort()=="author",
                "failed book order change leaves the previous sort active");
        click("diagnosticLogging");
        require(client.feedback()["result"]=="error" && client.diagnosticLogging()!=enabled &&
                item("diagnosticLogging")->property("checked").toBool()!=enabled,
                "failed diagnostic save still applies the checkbox change for this run");
        require(QDir().rmdir(preferences) && QFile::rename(preferences+".bak",preferences),
                "restore writable preferences");
        Client restarted(endpoint,data);
        require(waitForLibrary(restarted) && restarted.language()=="en" && restarted.localSort()=="author" &&
                restarted.diagnosticLogging()==enabled,
                "restart after a failed change restores the last saved language, sort and logging state");
        client.setLocalSort("recent");
        require(client.localSort()=="recent" && readObject(preferences).value("diagnosticLogging")==QJsonValue(enabled),
                "saving a new sort never commits temporary logging");
    }
    require(readObject(preferences)["extra"].toObject()==extra && bytes(updates)==oldUpdates,
            "shared settings preserve unknown fields and leave update preferences untouched");

    auto selector=item("accountSelector");
    require(selector && selector->property("currentIndex")==0,"account selector starts at confirmed connection");
    const QString accounts=data+"/accounts.json";
    require(QFile::rename(accounts,accounts+".bak") && QDir().mkdir(accounts),"force an account write failure");
    nextOption(selector);
    require(client.feedback()["result"]=="error" && client.username()=="demo" && client.server()==endpoint.toString() &&
            selector->property("currentIndex")==0 && selector->property("currentText")==client.accounts().at(0),
            "failed keyboard selection restores confirmed account label, server and username");
    require(QDir().rmdir(accounts) && QFile::rename(accounts+".bak",accounts),"restore writable accounts file");
    nextOption(selector);
    require(waitForLibrary(client) && selector->property("currentIndex")==1 && client.username()=="other" &&
            client.server()==other && !client.authenticated() && !client.hasSavedSession() && client.books().isEmpty() &&
            client.coverUrl(1).isEmpty(),"successful keyboard selection isolates session, library and cover");
    { Client restarted(endpoint,data);
      require(waitForLibrary(restarted) && restarted.server()==other && restarted.username()=="other" &&
              restarted.books().isEmpty() && !restarted.hasSavedSession() && restarted.coverUrl(1).isEmpty(),
              "restart immediately after keyboard selection retains the new account in isolation"); }
    require(client.configure(other,"third") && waitForLibrary(client) && selector->property("currentIndex")==2,
            "updated list tracks the confirmed account");
    { Client restart(endpoint,data); require(waitForLibrary(restart) && restart.username()=="third" && restart.server()==other &&
        restart.accounts().size()==3,"restart retains the selected account and list"); }
    require(QMetaObject::invokeMethod(window,"back"),"leave settings");
    require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }),"restore account with the EPUB");
    const QString reader="pbr:/webkit?##epubcfi(/6/2!/4/8/1)";
    for (bool remoteFirst:{false,true}) for (bool local:{false,true}) {
        profile=QString("controls-%1-%2").arg(remoteFirst).arg(local);
        position=reader;
        client.remoteFirst=remoteFirst;
        mode(fault,"progress_remote");
        require(!wait(client,[&] { client.syncFile(101); }) && until([&] {
            return client.progressConflict() && !client.busy() && item("conflictLocal") && item("conflictRemote");
        }),"real sync prepares two different position choices");
        const int before=progressPuts(root);
        const auto chosen=local ? "conflictLocal" : "conflictRemote";
        if (!remoteFirst && !local) {
            const auto saved=ClientWorkerCheck::record(client,"101");
            click("deferConflict");
            require(!client.progressConflict() && progressPuts(root)==before && position==reader &&
                    ClientWorkerCheck::record(client,"101")==saved,"deferring preserves both positions and the conflict record");
            require(QMetaObject::invokeMethod(window,"openSync") &&
                    QMetaObject::invokeMethod(window,"openSyncBook",Q_ARG(QVariant,QString("book:1"))),"open the conflict group from Sync");
            // Main.qml posts setUiContext via Qt.callLater. Finish navigation before sending a key.
            require(until([&] { return ClientWorkerCheck::uiContext(client)=="sync" && item("choosePosition-101"); }),
                    "file conflict action is available after switching to Sync");
            WorkerGate preview(ClientWorkerCheck::executor(client),&client);
            require(until([&] { return preview.entered->load(); }),"hold conflict preview worker");
            click("choosePosition-101");
            require(client.busy() && client.progressConflict() && !item("deferConflict")->isEnabled(),
                    "preview blocks dismissal while its worker is pending");
            QKeyEvent back(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
            QCoreApplication::sendEvent(window,&back);
            require(client.progressConflict() && window->property("route")=="syncDetail",
                    "Back cannot abandon an unfinished conflict preview");
            preview.open();
            require(until([&] { return client.progressConflict() && !client.busy() && item("conflictRemote"); }),
                    "file action reopens the saved conflict");
        }
        auto sourceOrder=[&] {
            auto remote=item("conflictRemote"), readerChoice=item("conflictLocal");
            if (!remote || !readerChoice) return false;
            const double remoteY=remote->mapToScene(QPointF()).y(), readerY=readerChoice->mapToScene(QPointF()).y();
            return remoteFirst ? remoteY<readerY : readerY<remoteY;
        };
        require(until(sourceOrder),"visible radio controls have the requested source order");
        require(!item("applyConflict")->isEnabled(),"dialog starts without an implicit selection");
        click(chosen);
        require(item(chosen)->property("checked").toBool() && item("applyConflict")->isEnabled(),
                "activating the radio control selects the source and enables confirmation");
        client.advanceRevision();
        require(until([&] { return item("conflictLocal") && item("conflictRemote") &&
            !item("conflictLocal")->property("checked").toBool() && !item("conflictRemote")->property("checked").toBool() &&
            !item("applyConflict")->isEnabled(); }),"a new revision clears selection even when both sources remain available");
        click(chosen);
        client.empty=true; client.advanceRevision();
        require(until([&] { return !item("conflictLocal") && !item("applyConflict")->isEnabled(); }),
                "empty revised data clears selection");
        client.empty=false; client.disableReader=true; client.advanceRevision();
        require(until([&] { return item("conflictLocal") && !item("conflictLocal")->isEnabled(); }),
                "unavailable position cannot be selected");
        client.disableReader=false; client.advanceRevision();
        require(until([&] { return item(chosen) && item(chosen)->isEnabled(); }),"valid revised position is available");
        click(chosen);
        require(wait(client,[&] { click("applyConflict"); }),"explicit control selection resolves real sync");
        require(progressPuts(root)==before+(local ? 1 : 0) &&
                (local ? position==reader : position.contains("epubcfi(/6/2!/4/62/1")),
                "source identity determines HTTP PUT or saved reader position in either row order");
    }
    profile="default";
}

#include "download_record_check.h"

void storageFailureChecks(const QUrl &endpoint,const QString &root,const QString &fault) {
#ifdef BOOKORBIT_STORAGE_CHECK
    int number=0;
    for (const auto failure:{StorageFailure::JournalFile,StorageFailure::JournalDirectory,StorageFailure::BookFile,
        StorageFailure::Rename,StorageFailure::BookDirectory,StorageFailure::RecordFile,StorageFailure::RecordDirectory,
        StorageFailure::OldUnlink,StorageFailure::JournalUnlink}) {
        const auto data=root+"/storage-failure-"+QString::number(++number);
        Client client(endpoint,data,nullptr,false); require(waitForLibrary(client),"registry snapshot loaded"); mode(fault,"");
        require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }),"login for isolated storage failure");
        wait(client,[&] { client.download(0); });
        require(waitForRecents(client) && waitForMaintenance(client),"initial download maintenance settles");
        client.showDownloaded(true); storageOld=client.localFile(0); storageScope=ClientWorkerCheck::scope(client);
        require(!storageOld.isEmpty(),"initial book exists before injected storage failure");
        const auto original=bytes(storageOld);
        mode(fault,"changed"); storageFaults=0; storageFailure=failure;
        wait(client,[&] { client.download(0); });
        require(waitForMaintenance(client) && storageFaults>0,"storage fault reaches the real Client transfer protocol");
        const bool afterCommit=failure==StorageFailure::OldUnlink || failure==StorageFailure::JournalUnlink;
        const bool rejected = failure==StorageFailure::JournalFile || failure==StorageFailure::BookFile ||
                              failure==StorageFailure::Rename;
        require((afterCommit || (QFile::exists(storageOld) && bytes(storageOld)==original)) &&
            QDir(storageScope+"/transfers").entryList({"*.json"}).isEmpty()==rejected &&
            (!rejected || QDir(storageScope).entryList({"*.part"}).isEmpty()),
            "F05 clean definite pre-promotion failures and retain the journal for uncertain replacements");
        if (failure==StorageFailure::RecordDirectory)
            require(QDir(storageScope).entryList({"101-*.epub"}).size()>=2,"unconfirmed record replacement retains both book versions");
        storageFailure=StorageFailure::None;
        QString retried;
        QByteArray retriedBytes;
        const bool retryWrite = failure==StorageFailure::RecordFile || failure==StorageFailure::RecordDirectory;
        if (retryWrite) {
            require(wait(client,[&] { client.download(0); }),"retry succeeds after the registry write error clears");
            require(waitForRecents(client) && waitForMaintenance(client),"successful retry maintenance settles");
            retried=client.localFile(0); retriedBytes=bytes(retried);
            require(retried!=storageOld && retriedBytes!=original,"successful retry selects the replacement book");
            require(QDir(storageScope+"/transfers").entryList({"*.json"}).isEmpty(),
                "successful retry retires earlier transfer journals before restart");
        }
        Client restarted(endpoint,data,nullptr,false); require(waitForLibrary(restarted),"registry snapshot loaded");
        require((restarted.configure(endpoint.toString(),"demo") && waitForLibrary(restarted)) && waitForRecents(restarted) && waitForMaintenance(restarted),"restart rechecks and confirms transfer state");
        const auto selected=restarted.localFile(0);
        require(!selected.isEmpty() && QFileInfo::exists(selected),"restart keeps the file selected by the persisted registry");
        if (retryWrite) {
            require(selected==retried && bytes(selected)==retriedBytes,"restart preserves the successfully retried book and its bytes");
            require(QDir(storageScope+"/transfers").entryList({"*.json"}).isEmpty() &&
                QDir(storageScope).entryList({"101-*.epub"})==QStringList{QFileInfo(selected).fileName()},
                "registry write failure, successful retry and restart leave no obsolete journal or book copy");
        }
    }
    storageScope.clear(); storageOld.clear(); mode(fault,"");
#else
    Q_UNUSED(endpoint); Q_UNUSED(root); Q_UNUSED(fault);
#endif
}

void coverCancellationChecks(Client &client,QObject *window,const QString &fault) {
    require(waitForRecents(client),"history settles before cover cancellation");
    auto &executor=ClientWorkerCheck::executor(client); WorkerGate gate(executor,&client);
    require(until([&] { return gate.entered->load(); }),"hold worker before stale cover decode");
    const auto before=client.presentationWork().coverDecodes;
    mode(fault,"cover_changed"); require(wait(client,[&] { client.refresh(); }),"queue a cover behind occupied worker");
    require(until([&] { return ClientWorkerCheck::coverPending(client); }),"cover decode task is queued");
    ClientWorkerCheck::stopCovers(client);
    require(wait(client,[&] { client.refresh(); }),"queue a fresh cover generation");
    require(until([&] { return ClientWorkerCheck::coverPending(client); }),"fresh cover retains its own task token");
    auto *navigation=window->findChild<QQuickItem *>("navigationButton");
    require(navigation && navigation->isEnabled() && QMetaObject::invokeMethod(navigation,"clicked") &&
            window->property("route")=="settings","open settings while the cover decoder is waiting");
    gate.open(); require(until([&] { return !ClientWorkerCheck::coverPending(client); }),"fresh cover completes after stale work drains");
    require(window->property("route")=="settings" && !window->findChild<QQuickItem *>("coverCatalog") &&
            QMetaObject::invokeMethod(navigation,"clicked") && window->property("route")=="list",
            "background cover completion preserves settings and Back restores catalog");
    require(client.presentationWork().coverDecodes==before+1,"cancelled queued cover never decodes and cannot cancel its successor");
    mode(fault,""); require(wait(client,[&] { client.refresh(); }),"restore cover fixture version");
    require(until([&] { return !ClientWorkerCheck::coverPending(client); }),"restored cover completes");
}

void cleanupRaces(const QUrl &endpoint,const QString &root,const QByteArray &epub) {
    for(int race=0;race<4;++race) {
        Client client(endpoint,root+"/cleanup-race-"+QString::number(race),nullptr,false); require(waitForLibrary(client),"registry snapshot loaded");
        require((client.configure(endpoint.toString(),"demo") && waitForLibrary(client)),"configure cleanup race account");
        require(waitForRecents(client),"cleanup race history settles");
        const auto scope=ClientWorkerCheck::scope(client);
        const auto stem="700-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto path=scope+"/"+stem+".epub",journal=scope+"/transfers/"+stem+".json";
        const QJsonObject file{{"id",700},{"format","epub"},{"role","primary"}};
        const QJsonObject book{{"id",700},{"title","Cleanup race"},{"selectedFile",file},{"files",QJsonArray{file}}};
        const QJsonObject record{{"bookId",700},{"fileId",700},{"filename",stem+".epub"},{"format","epub"},
            {"sha256",QString::fromLatin1(QCryptographicHash::hash(epub,QCryptographicHash::Sha256).toHex())},
            {"bytes",epub.size()},{"book",book}};
        require(QDir().mkpath(scope+"/transfers"),"create cleanup transfer fixture");
        mode(path,epub); mode(scope+"/records/700.json",QJsonDocument(record).toJson());
        mode(journal,QJsonDocument(QJsonObject{{"fileId",700},{"previous",QJsonObject{}},{"next",record}}).toJson());
        auto &executor=ClientWorkerCheck::executor(client);
        WorkerGate first(executor,&client);
        require(until([&] { return first.entered->load(); }),"hold old cleanup");
        ClientWorkerCheck::store(client,"700",record); ClientWorkerCheck::cleanup(client);
        require(ClientWorkerCheck::cleanupRunning(client),"old cleanup is scheduled");
        const auto old=ClientWorkerCheck::cleanupId(client);
        WorkerGate next(executor,&client);
        if(race==3) {
            first.open();
            QElapsedTimer deadline; deadline.start();
            while(!next.entered->load() && deadline.elapsed()<10000) QThread::msleep(1);
            require(next.entered->load(),"old work completes before its GUI callback");
        }
        if(race==0 || race==3) {
            client.logout();
            require(ClientWorkerCheck::cleanupCancelled(client),"logout explicitly cancels cleanup state");
            ClientWorkerCheck::cleanup(client);
        } else if(race==1) {
            ClientWorkerCheck::invalidateSession(client);
            require(ClientWorkerCheck::cleanupCancelled(client),"session invalidation explicitly cancels cleanup state");
            ClientWorkerCheck::cleanup(client);
        } else { ClientWorkerCheck::cancelCleanup(client); ClientWorkerCheck::cleanup(client); }
        const auto fresh=ClientWorkerCheck::cleanupId(client);
        require(fresh>old && ClientWorkerCheck::cleanupRunning(client),"a fresh cleanup can be scheduled after cancellation");
        first.open(); require(until([&] { return next.entered->load(); }),"old cleanup drains before fresh work");
        QCoreApplication::processEvents();
        require(ClientWorkerCheck::cleanupRunning(client) && ClientWorkerCheck::cleanupId(client)==fresh && QFile::exists(journal),"old callback cannot clear the fresh task or consume its journal");
        next.open();
        require(waitForMaintenance(client) && !QFile::exists(journal) && bytes(path)==epub,"fresh cleanup finishes and preserves the registered book");
    }
}

void commitBoundaryChecks(const QUrl &endpoint,const QString &root,const QString &fault) {
#ifdef BOOKORBIT_STORAGE_CHECK
    const auto previousPosition=position;
    const auto data=root+"/first-download-commit";
    {
        Client client(endpoint,data,nullptr,false); require(waitForLibrary(client),"empty registry loaded for commit race");
        mode(fault,""); position.clear();
        require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }),"commit race signs in");
        storageScope=ClientWorkerCheck::scope(client); recordEntered=false; releaseRecord=false; holdRecord=true;
        client.download(0);
        require(until([&] { return recordEntered.load(); }),"worker stops inside records/101.json fsync before replacement");
        ClientWorkerCheck::cleanup(client); client.cancelDownload();
        int ticks=0; QTimer timer; QObject::connect(&timer,&QTimer::timeout,[&] { ++ticks; }); timer.start(5);
        require(client.busy() && client.downloading() && !client.downloadCancellable() && until([&] { return ticks>=5; }),
            "GUI cancel during commit keeps busy, blocks cleanup and still processes events");
        require(wait(client,[&] { releaseRecord=true; }) && waitForMaintenance(client),"commit completes before cleanup can run");
        client.showDownloaded(true);
        require(!client.localFile(0).isEmpty(),"first committed file remains registered in memory");
    }
    Client restarted(endpoint,data); require(waitForLibrary(restarted) && waitForMaintenance(restarted),"restart after commit race");
    require(!restarted.localFile(0).isEmpty() && QFile::exists(restarted.localFile(0)),"restart never sees a registry pointing to a deleted first download");

    Client client(endpoint,root+"/progress-intents",nullptr,false); require(waitForLibrary(client),"progress intent fixture loaded");
    mode(fault,""); position.clear();
    require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }) && wait(client,[&] { client.download(0); }),"progress intent fixture downloads");
    storageScope=ClientWorkerCheck::scope(client);
    const QString base="epubcfi(/6/2!/4/62/1)";
    for (bool incoming:{true,false}) for (const auto failure:{StorageFailure::RecordFile,StorageFailure::ProgressDirectory}) {
        auto record=ClientWorkerCheck::record(client,"101");
        record.remove("syncStatus");
        record["progress"]=incoming ? QJsonObject{} : QJsonObject{{"profile",profile},{"localBase",base},
            {"remoteBase",QJsonObject{{"cfi",base},{"pageNumber",QJsonValue::Null},{"percentage",40}}}};
        require(ClientWorkerCheck::save(client,"101",record),"seed explicit baseline for intent fault");
        position=incoming ? QString{} : "pbr:/webkit?##epubcfi(/6/2!/4/6/1)";
        const auto beforePosition=position; const int before=progressPuts(root), attempts=nativeAttempts;
        mode(fault,"progress_remote"); storageFaults=0; storageFailure=failure;
        require(!wait(client,[&] { client.syncFile(101); }) && storageFaults>0 && progressPuts(root)==before &&
                nativeAttempts==attempts && position==beforePosition,
            "failed file or directory fsync blocks both native mutation and server PUT");
        storageFailure=StorageFailure::None;
        const auto saved=QJsonDocument::fromJson(bytes(storageScope+"/records/101.json")).object()["progress"].toObject();
        if (failure==StorageFailure::ProgressDirectory)
            require(saved.contains(incoming ? "pending" : "outgoing"),"unconfirmed replacement retains the visible recovery intent");
        Client recovery(endpoint,root+"/progress-intents"); require(waitForLibrary(recovery),"restart loads progress journal after storage fault");
        require(ClientWorkerCheck::record(recovery,"101")["progress"]==saved,"disk and memory agree after restart of failed intent");
    }
    {
        auto record=ClientWorkerCheck::record(client,"101"); record["syncStatus"]=QJsonObject{{"state","synced"}};
        storageFaults=0; storageFailure=StorageFailure::ProgressDirectory;
        const bool saved=ClientWorkerCheck::save(client,"101",record);
        storageFailure=StorageFailure::None;
        require(!saved && storageFaults>0 && ClientWorkerCheck::record(client,"101")==record &&
            QJsonDocument::fromJson(bytes(storageScope+"/records/101.json")).object()==record,
            "unconfirmed record sync reports failure while memory matches the replaced file");
    }
    position=previousPosition; mode(fault,"");
#else
    Q_UNUSED(endpoint) Q_UNUSED(root) Q_UNUSED(fault)
#endif
}

void workerRaces(Client &client,const QString &root,const QString &fault) {
    auto &executor=ClientWorkerCheck::executor(client);
    require(waitForRecents(client),"history settled before worker races");
    {
        const auto path=client.localFile(0);
        history={"default",true,{{path,{1,100}}}};
        client.refreshRecents(); require(waitForRecents(client) && !client.recentBook().isEmpty(),"seed current profile history");
        WorkerGate gate(executor,&client);
        require(until([&] { return gate.entered->load(); }),"hold worker during history refresh");
        client.refreshRecents(); profile="worker-history-other"; history.files.clear(); client.refreshRecents();
        require(client.recentBook().isEmpty() && !client.historyAvailable(),"profile switch immediately removes the old history");
        gate.open(); require(waitForRecents(client) && client.historyAvailable() && client.recentBook().isEmpty(),
                             "late old-profile history is rejected before the fresh snapshot is published");
        profile="default"; history={}; client.refreshRecents(); require(waitForRecents(client),"restore history fixture");
    }
    {
        WorkerGate gate(executor,&client);
        require(until([&] { return gate.entered->load(); }),"occupy worker before opening");
        opened=false; client.open(0);
        int ticks=0; QTimer timer; QObject::connect(&timer,&QTimer::timeout,[&] { ++ticks; }); timer.start(5);
        require(client.busy() && until([&] { return ticks>=5; }) && !opened,
                "open publishes busy and GUI timers keep running before hashing starts");
        require(wait(client,[&] { gate.open(); }) && opened,"opening resumes after worker completion");
    }
    const QString path=client.localFile(0); const auto original=bytes(path);
    position="pbr:/webkit?##epubcfi(/6/2!/4/6/1)";
    for(int race=0;race<4;++race) {
        WorkerGate gate(executor,&client);
        require(until([&] { return gate.entered->load(); }),"occupy worker before sync");
        const int before=progressPuts(root); client.syncFile(101);
        require(client.busy(),"sync publishes busy before local parsing and hashing");
        if(race==0) profile="changed-during-worker";
        if(race==1) position="pbr:/webkit?##epubcfi(/6/2!/4/8/1)";
        if(race==2) ClientWorkerCheck::changeAccount(client);
        if(race==3) { auto modified=original; modified[modified.size()-1]^=1; mode(path,modified); }
        require(!wait(client,[&] { gate.open(); }) && progressPuts(root)==before && !client.progressConflict(),
                "changed profile, reader position, account or same-size file blocks a stale sync write");
        profile="default"; position="pbr:/webkit?##epubcfi(/6/2!/4/6/1)";
        if(race==3) mode(path,original);
    }
    {
        WorkerGate gate(executor,&client);
        require(until([&] { return gate.entered->load(); }),"occupy worker before verification");
        client.verifyLibrary();
        require(client.busy() && !wait(client,[&] { client.cancelLibraryVerification(); }),"preflight verification cancels immediately");
        require(wait(client,[&] { client.openFile(101); QTimer::singleShot(20,&client,[&] { gate.open(); }); }),
                "cancelled verification cannot finish a newer queued opening");
    }
    {
        WorkerGate gate(executor,&client);
        require(until([&] { return gate.entered->load(); }),"occupy worker during post-download validation");
        client.download(1);
        require(until([&] { return bool(ClientWorkerCheck::task(client)); }) && client.downloading(),
                "download remains cancellable while its worker validation is pending");
        require(!wait(client,[&] { client.cancelDownload(); }) && !client.downloading(),"post-download preparation cancels immediately");
        require(wait(client,[&] { client.openFile(101); QTimer::singleShot(20,&client,[&] { gate.open(); }); }) && bytes(path)==original,
                "cancelled download result cannot register a file or finish a newer operation");
    }
    {
        mode(fault,"changed");
        WorkerGate first(executor,&client);
        require(until([&] { return first.entered->load(); }),"hold download before old-file hash");
        client.download(0);
        require(until([&] { return bool(ClientWorkerCheck::task(client)); }),"old-file hash is queued");
        const auto oldTask=ClientWorkerCheck::task(client);
        WorkerGate validation(executor,&client); first.open();
        require(until([&] { return validation.entered->load() && ClientWorkerCheck::task(client)!=oldTask; }),
                "hold download between old-file hash and EPUB validation");
        auto modified=original; modified[modified.size()-1]^=1; mode(path,modified);
        require(!wait(client,[&] { validation.open(); }) && client.localFile(0)==path && bytes(path)==modified,
                "old file changed during staging prevents publishing a replacement");
        mode(path,original); mode(fault,"");
    }
    // Hold the second worker pass after GET, then replace the local file at the same size.
    mode(fault,"slow_progress");
    const int before=progressPuts(root); client.syncFile(101);
    const auto localTask=ClientWorkerCheck::task(client);
    // Poll the fixture request count without changing client state.
    const auto gets=[&] { QFile file(root+"/requests.json"); if(!file.open(QIODevice::ReadOnly)) return 0; return QJsonDocument::fromJson(file.readAll()).object()["GET /api/v1/reading-progress?fileId=101"].toInt(); };
    const int initialGets=gets();
    require(until([&] { return gets()>initialGets; }),"server GET begins after the first hash");
    WorkerGate remoteGate(executor,&client);
    require(until([&] { return remoteGate.entered->load(); }),"hold worker during remote response");
    require(until([&] { return ClientWorkerCheck::task(client)!=localTask; }),"second integrity pass is queued after network response");
    auto modified=original; modified[modified.size()-1]^=1; mode(path,modified);
    require(!wait(client,[&] { remoteGate.open(); }) && progressPuts(root)==before,"second full hash rejects a same-size rewrite after GET");
    mode(path,original); mode(fault,"");
    for (int race=0;race<5;++race) {
        mode(fault,"slow_progress"); position="pbr:/webkit?##epubcfi(/6/2!/4/6/1)";
        const auto oldRecord=ClientWorkerCheck::record(client,"101"); const int beforePut=progressPuts(root),beforeGet=gets();
        client.syncFile(101); const auto localTask=ClientWorkerCheck::task(client);
        require(until([&] { return gets()>beforeGet; }),"action race reaches server GET");
        WorkerGate analysisGate(executor,&client);
        require(until([&] { return analysisGate.entered->load() && ClientWorkerCheck::task(client)!=localTask; }),"hold decision validation after GET");
        const auto analysisTask=ClientWorkerCheck::task(client); WorkerGate actionGate(executor,&client); analysisGate.open();
        require(until([&] { return actionGate.entered->load() && ClientWorkerCheck::task(client)!=analysisTask; }),"chosen action is queued after the decision");
        if (race==0) profile="changed-during-preparation";
        if (race==1) position="pbr:/webkit?##epubcfi(/6/2!/4/8/1)";
        if (race==2) ClientWorkerCheck::changeAccount(client);
        if (race==3) { auto modified=original; modified[modified.size()-1]^=1; mode(path,modified); }
        if (race==4) { auto record=oldRecord; record["progress"]=QJsonObject{{"profile",profile},{"localBase","changed"}}; ClientWorkerCheck::store(client,"101",record); }
        require(!wait(client,[&] { actionGate.open(); }) && progressPuts(root)==beforePut,
                "late prepared action cannot write after profile, reader, account, file or journal changes");
        profile="default"; position="pbr:/webkit?##epubcfi(/6/2!/4/6/1)";
        if (race==3) mode(path,original);
        if (race==4) ClientWorkerCheck::store(client,"101",oldRecord);
        mode(fault,"");
    }
}

static void orphanCleanupRaces(const QString &root) {
    enum class Race { Unchanged, NewRecord, NewJournal, DamagedJournal };
    const auto epub = bytes(root + "/plain.epub");
    const auto digest = QString::fromLatin1(QCryptographicHash::hash(epub, QCryptographicHash::Sha256).toHex());
    const auto stem = [] { return "700-" + QUuid::createUuid().toString(QUuid::WithoutBraces); };
    for (auto race : {Race::Unchanged, Race::NewRecord, Race::NewJournal, Race::DamagedJournal}) {
        const auto scope = root + "/orphan-race-" + QString::number(int(race));
        const auto a = stem(), b = stem();
        const auto current = scope + "/" + a + ".epub", orphan = scope + "/" + b + ".epub";
        const auto record = scope + "/records/700.json";
        const auto journal = scope + "/transfers/" + (race == Race::DamagedJournal ? a : b) + ".json";
        const QJsonObject first{{"fileId", 700}, {"bookId", 700}, {"filename", a + ".epub"},
                                {"format", "epub"}, {"sha256", digest}, {"bytes", epub.size()}};
        auto second = first;
        second["filename"] = b + ".epub";
        require(QDir().mkpath(scope + "/transfers") && writeObject(record, first), "seed orphan race registry");
        mode(current, epub);
        mode(orphan, epub);
        if (race == Race::DamagedJournal)
            require(writeObject(journal, {{"fileId", 700}, {"previous", QJsonObject{}}, {"next", first}}),
                    "existing transfer protects only the current file before discovery");

        FileExecutor files;
        DownloadRegistry registry(files, [] { return false; }, {});
        registry.load(scope, [] {});
        require(until([&] { return !registry.loading(); }) && registry.canCleanup() &&
                registry.knownFiles().value(700) == current, "load the original registration before cleanup");
        auto &cleanup = registry.cleanup();
        cleanup.run();
        // The sequential worker queues its result on the GUI thread before
        // entering the next job. Do not process any GUI events until the change.
        WorkerGate afterDiscovery(files, &registry);
        QElapsedTimer deadline;
        deadline.start();
        while (!afterDiscovery.entered->load() && deadline.elapsed() < 10000) QThread::msleep(1);
        require(afterDiscovery.entered->load() && cleanup.running() && QFile::exists(orphan),
                "hold the orphan discovery result before GUI acceptance");
        if (race == Race::NewRecord) {
            require(writeObject(record, second), "another writer registers the candidate after discovery");
        } else if (race == Race::NewJournal) {
            require(writeObject(journal, {{"fileId", 700}, {"previous", first}, {"next", second}}),
                    "an unconfirmed transfer claims the candidate after discovery");
            registry.blockTransfer(journal);
        } else if (race == Race::DamagedJournal) {
            mode(journal, "{");
        }
        afterDiscovery.open();
        require(until([&] { return !cleanup.running() && !cleanup.pending(); }) &&
                bytes(current) == epub && readObject(record) == (race == Race::NewRecord ? second : first),
                "cleanup settles without altering either the original copy or the on-disk registration");
        if (race == Race::Unchanged)
            require(!QFile::exists(orphan), "unchanged evidence permits removal of a private orphan");
        else if (race == Race::NewRecord)
            require(QFile::exists(orphan) && bytes(orphan) == epub, "a new disk registration protects the former orphan");
        else if (race == Race::NewJournal)
            require(QFile::exists(orphan) && bytes(orphan) == epub && readObject(journal)["next"].toObject() == second,
                    "a new unconfirmed journal protects the former orphan");
        else
            require(QFile::exists(orphan) && bytes(orphan) == epub && bytes(journal) == "{",
                    "a damaged journal prevents fallback orphan deletion");
    }
}

static void registryIntentChecks(const QString &root) {
    using Source = DownloadRegistry::MetadataSource;
    const auto scope = root + "/registry-intent";
    const auto source = root + "/plain.epub";
    const auto content = bytes(source);
    const auto digest = QString::fromLatin1(QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex());
    const QJsonObject first{{"id", 101}, {"format", "epub"}, {"role", "content"}};
    const QJsonObject second{{"id", 102}, {"format", "epub"}, {"role", "content"}};
    const auto makeRecord = [&](int bookId, const QJsonObject &file) {
        const QJsonObject book{{"id", bookId}, {"title", "Original"}, {"selectedFile", file}, {"readingProgress", 37}};
        return QJsonObject{{"bookId", bookId}, {"fileId", file.value("id")}, {"format", "epub"},
                           {"sha256", digest}, {"bytes", content.size()}, {"book", book}};
    };
    auto one = makeRecord(1, first), two = makeRecord(1, second);
    one["progress"] = QJsonObject{{"profile", profile}, {"localBase", "epubcfi(/6/2!/4/2/1:2)"}};
    two["progress"] = QJsonObject{{"profile", profile}, {"conflictLocal", "epubcfi(/6/2!/4/2/1:3)"},
                                  {"conflictRemote", QJsonObject{{"cfi", "epubcfi(/6/2!/4/2/1:4)"}}}};
    const auto unrelated = makeRecord(2, {{"id", 103}, {"format", "epub"}, {"role", "content"}});
    const QJsonObject legacy{{"101", one}, {"102", two}};
    require(writeObject(scope + "/downloads.json", legacy) &&
            writeObject(scope + "/records/103.json", unrelated) &&
            QFile::copy(source, scope + "/101.epub") && QFile::copy(source, scope + "/102.epub"),
            "seed two legacy editions and an unrelated current record");
    const auto otherStamp = fileStamp(scope + "/records/103.json");
    QJsonObject expected;
    {
        FileExecutor files;
        DownloadRegistry registry(files, [] { return false; }, {});
        registry.load(scope, [] {});
        require(until([&] { return !registry.loading(); }) && registry.canCleanup() &&
                readObject(scope + "/downloads-v1.json") == legacy && !QFile::exists(scope + "/downloads.json") &&
                registry.knownFiles().value(101) == scope + "/101.epub" && registry.knownFiles().value(102) == scope + "/102.epub" &&
                registry.record("101")["sha256"] == digest && registry.record("102")["progress"] == two["progress"],
                "migration keeps both files, digest, reading baseline and conflict state");

        // The response was prepared before the intent. Deliver it only after
        // the newer progress record has been written and accepted in memory.
        const QJsonObject detail{{"id", 1}, {"title", "Delayed detail"}, {"files", QJsonArray{first, second}},
                                 {"selectedFile", second}, {"authors", QJsonArray{"Author"}}};
        const auto deliver = [&registry, detail] { return registry.updateMetadata(detail, Source::Detail); };
        int visits = 0, writes = 0;
        registry.metadataVisit = [&] { ++visits; };
        registry.recordWrite = [&] { ++writes; };
        const auto before = registry.record("101");
        const auto beforeStamp = fileStamp(registry.recordPath("101"));
        const DownloadRegistry::Intent intent{"101", scope + "/101.epub", profile,
                                               registry.generation(), registry.revision("101")};
        const QJsonObject outgoing{{"cfi", "epubcfi(/6/2!/4/2/1:3)"}, {"percentage", 42}};
        WorkerGate gate(files, &registry);
        require(until([&] { return gate.entered->load(); }), "hold the worker before writing the progress intent");
        bool confirmed = false;
        const auto task = registry.saveProgressIntent(intent, DownloadRecord::Upload{outgoing},
            [&](const FileCommitResult &result, const FileStamp &stamp, bool cancelled, const QJsonObject &) {
                confirmed = !cancelled && result.state == FileCommitState::Complete && stamp == fileStamp(intent.path);
            });
        require(task && !registry.reserveRecordWrite("101", intent.revision),
                "only one writer can reserve an edition for a progress intent");
        const auto partial = registry.updateMetadata({{"id", 1}, {"coverVersion", 4}}, Source::Page);
        require(!partial.ok() && partial.changed == QStringList{"102"} && partial.outcomes.size() == 2 &&
                partial.outcomes.value("101") == FileCommitState::FailedBeforeReplace &&
                partial.outcomes.value("102") == FileCommitState::Complete && visits == 2 && writes == 2 &&
                registry.record("101") == before && fileStamp(registry.recordPath("101")) == beforeStamp &&
                readObject(registry.recordPath("101")) == before &&
                readObject(registry.recordPath("102"))["book"].toObject()["coverVersion"] == 4,
                "page metadata reports partial persistence without touching the reserved file");
        gate.open();
        require(until([&] { return confirmed; }) && !registry.reserveRecordWrite("101", intent.revision),
                "the old revision cannot reserve another write after the intent commits");
        const auto progress = registry.progressState("101", profile);
        require(progress["outgoing"] == outgoing && progress["localBase"] == one["progress"].toObject()["localBase"] &&
                readObject(registry.recordPath("101"))["progress"] == progress, "progress intent and previous baseline are durable");
        const auto updated = deliver();
        require(updated.ok() && updated.changed.size() == 2 && visits == 4 && writes == 4 &&
                registry.progressState("101", profile) == progress && registry.record("102")["progress"] == two["progress"],
                "delayed detail updates both editions without reverting the intent or conflict");
        for (const auto &id : {"101", "102"}) {
            const auto record = registry.record(id);
            const auto book = record["book"].toObject();
            require(book["selectedFile"].toObject()["id"] == record["fileId"] && book["readingProgress"] == 37 &&
                    book["title"] == "Delayed detail" && readObject(registry.recordPath(id)) == record,
                    "each persisted edition keeps its own selection and omitted percentage");
        }
        require(deliver().changed.isEmpty() && writes == 4 && visits == 6 &&
                registry.record("103") == unrelated && fileStamp(registry.recordPath("103")) == otherStamp,
                "repeating identical metadata skips disk writes and never visits an unrelated book");
        expected = registry.records();
    }
    FileExecutor files;
    DownloadRegistry restarted(files, [] { return false; }, {});
    restarted.load(scope, [] {});
    require(until([&] { return !restarted.loading(); }) && restarted.records() == expected,
            "restart restores the same editions, progress intent, conflict and newer metadata from disk");

    const auto otherScope = root + "/other-registry";
    auto other = expected["101"].toObject();
    other["progress"] = QJsonObject{{"profile", "other"}};
    require(writeObject(otherScope + "/records/101.json", other), "seed the same file ID in a second account");
    bool stalePublished = false;
    restarted.load(scope, [&] { stalePublished = true; });
    WorkerGate nextAccount(files, &restarted);
    QElapsedTimer deadline;
    deadline.start();
    while (!nextAccount.entered->load() && deadline.elapsed() < 10000) QThread::msleep(1);
    require(nextAccount.entered->load(), "hold delivery of the completed first account snapshot");
    restarted.load(otherScope, [] {});
    QCoreApplication::processEvents();
    require(!stalePublished && restarted.loading() && !restarted.hasRecords() && restarted.knownFiles().isEmpty(),
            "a queued snapshot cannot publish the previous account's records or local paths");
    nextAccount.open();
    require(until([&] { return !restarted.loading(); }) && restarted.scope() == otherScope &&
            restarted.records() == QJsonObject{{"101", other}} && restarted.knownFiles().value(101).isEmpty(),
            "the second account has its own progress and no file borrowed from the first");
    restarted.load(scope, [] {});
    require(until([&] { return !restarted.loading(); }) && restarted.records() == expected &&
            restarted.knownFiles().value(101) == scope + "/101.epub", "switching back restores the original account");
}

void registryChecks(const QUrl &endpoint,const QString &root) {
    Client client(endpoint,root+"/registry-race"); require(waitForLibrary(client),"registry race initial state");
    auto &executor=ClientWorkerCheck::executor(client);
    WorkerGate gate(executor,&client); require(until([&] { return gate.entered->load(); }),"hold registry worker");
    ClientWorkerCheck::reload(client);
    require(client.libraryLoading() && client.busy() && client.books().isEmpty(),"registry loading is visible before its scan starts");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("client",&client);
    engine.rootContext()->setContextProperty("screenWidth",600); engine.rootContext()->setContextProperty("screenHeight",800);
    engine.load(QUrl("qrc:/Main.qml")); require(!engine.rootObjects().isEmpty(),"loading QML creates a window while worker waits");
    auto window=qobject_cast<QQuickWindow *>(engine.rootObjects().first()); bool frame=false;
    QObject::connect(window,&QQuickWindow::frameSwapped,&client,[&] { frame=true; }); window->show(); window->requestUpdate();
    require(until([&] { return frame; }) && client.libraryLoading(),"first QML frame renders before full registry scan completes");
    const auto splash=window->findChild<QObject *>("startupScreen");
    const auto splashIcon=window->findChild<QObject *>("startupIcon");
    const auto splashTitle=window->findChild<QObject *>("startupTitle");
    require(splash && splash->property("visible").toBool() && splashIcon && splashIcon->property("status").toInt()==1
            && splashTitle && splashTitle->property("text").toString()=="BookOrbit client", "first frame shows startup icon and title while registry waits");
    const auto message=window->findChild<QObject *>("operationMessage");
    require(message && message->property("text").toString().contains("Загрузка"),"first frame displays downloaded-library loading state");
    // A second generation must remain loading when the first cancelled callback arrives.
    WorkerGate next(executor,&client); ClientWorkerCheck::reload(client); gate.open();
    require(until([&] { return next.entered->load(); }),"old registry drains before newer generation");
    QCoreApplication::processEvents(); require(client.libraryLoading(),"old account-generation callback cannot publish or clear loading");
    next.open(); require(waitForLibrary(client) && waitForRecents(client),"new registry generation publishes successfully");
    require(!splash->property("visible").toBool(),"startup screen disappears when local library is ready");
    WorkerGate reload(executor,&client); require(until([&] { return reload.entered->load(); }),"hold later registry reload");
    ClientWorkerCheck::reload(client);
    require(client.libraryLoading() && !splash->property("visible").toBool(),"later registry reload does not reopen startup screen");
    reload.open(); require(waitForLibrary(client) && waitForRecents(client),"later registry reload completes");
    client.resetPresentationWork(); client.refreshRecents();
    require(waitForRecents(client) && client.presentationWork().localFileChecks==0,"full recents preparation performs no GUI localFile checks");
}

void modelChecks() {
    for (int size:{100,1000,5000}) {
        LibraryModel model; QVariantList values;
        for (int i=0;i<size;++i) values.append(QVariantMap{{"bookId",i+1},{"title",QString::number(i)}});
        model.replace(values,true); model.sequenceVisits=model.indexVisits=model.lookups=0;
        model.replace(values,false);
        require(model.sequenceVisits==quint64(size) && !model.lookups && !model.indexVisits,
            "unchanged model reconciliation visits each typed ID once without lookup or reindexing");
        model.move(0,size-1); model.move(size-1,1); model.remove(0); model.insert(0,{{"bookId",size+1}});
        bool indexed=true; for (int i=0;i<model.rowCount();++i) indexed=indexed && model.rowFor(model.idAt(i))==i;
        require(indexed,"model index follows moves, insertions and removals");
        std::printf("MEASURE: same_order_rows=%d sequence_visits=%d lookups=0 index_visits=0\n",size,size);
    }
}

void presentationChecks(QGuiApplication &app, QTranslator &russian, const QUrl &endpoint, const QString &root) {
    const QString data=root+"/presentation", source=root+"/plain.epub";
    QString scope;
    { Client seed(endpoint,data); require(waitForLibrary(seed),"registry snapshot loaded"); require((seed.configure(endpoint.toString(),"demo") && waitForLibrary(seed)),"configure presentation account"); scope=seed.downloadDirectory(); }
    const auto content=bytes(source);
    const QString digest=QString::fromLatin1(QCryptographicHash::hash(content,QCryptographicHash::Sha256).toHex());
    QJsonObject choices;
    for (int i=0; i<1000; ++i) {
        const int bookId=10000+i, fileId=50000+i;
        const QJsonObject file{{"id",fileId},{"format","epub"},{"role","content"},{"sizeBytes",content.size()}};
        const QJsonObject book{{"id",bookId},{"title",QString("Книга %1").arg(i,4,10,QChar('0'))},
            {"authors",QJsonArray{QString("Автор %1").arg(999-i,4,10,QChar('0'))}},
            {"files",QJsonArray{file}},{"selectedFile",file}};
        QJsonObject record{{"bookId",bookId},{"fileId",fileId},{"sha256",digest},{"bytes",content.size()},
            {"format","epub"},{"filename",QString::number(fileId)+".epub"},{"book",book}};
        if (!i) record["progress"]=QJsonObject{{"profile",profile},{"pending",QJsonObject{{"cfi","epubcfi(/6/2!/4/2/1:3)"}}}};
        mode(scope+"/records/"+QString::number(fileId)+".json",QJsonDocument(record).toJson());
        require(QFile::copy(source,scope+"/"+QString::number(fileId)+".epub"),"copy isolated library file");
        choices[QString::number(bookId)]=fileId;
    }
    mode(scope+"/file-choices.json",QJsonDocument(choices).toJson());
    history.available=true; history.files[scope+"/50007.epub"]={10007,100};
    Client client(endpoint,data); require(waitForLibrary(client),"registry snapshot loaded");
    require(waitForRecents(client),"initial history snapshot completes");
    client.resetPresentationWork();
    QElapsedTimer clock; clock.start();
    const auto first=client.books();
    const auto elapsed=clock.nsecsElapsed();
    const auto initial=client.presentationWork();
    require(first.size()==1000 && initial.libraryBuilds==1 && initial.librarySorts==1 && initial.localFileChecks==0,
        "1000-book GUI snapshot uses worker metadata and groups/sorts once");
    std::printf("MEASURE: books=1000 build_ms=%.3f file_checks=%llu builds=%llu sorts=%llu\n",
        elapsed/1000000.0,static_cast<unsigned long long>(initial.localFileChecks),
        static_cast<unsigned long long>(initial.libraryBuilds),static_cast<unsigned long long>(initial.librarySorts));
    for (int i=0; i<10; ++i)
        require(client.books()==first && client.recentBook()["fileId"].toInt()==50007,"repeated getters share the library snapshot");
    require(client.presentationWork()==initial,"repeated getters perform no presentation work");
    const auto summary=client.syncSummary();
    const auto syncWork=client.presentationWork();
    require(summary["total"].toInt()==1000 && syncWork.syncBuilds==1 && syncWork.syncSorts==1 &&
            syncWork.localFileChecks==0,"sync list and counters build one separate snapshot");
    require(client.syncBooks().size()==1000 && !summary.contains("books") && client.syncSummary()==summary,"sync aggregates exclude snapshots and the explicit C++ snapshot remains available");
    client.searchDownloaded("КНИГА 0007");
    require(client.books().size()==1 && client.books().first().toMap()["bookId"].toInt()==10007 &&
            client.recentBook().isEmpty() && client.presentationWork().localFileChecks==syncWork.localFileChecks &&
            client.presentationWork().libraryBuilds==syncWork.libraryBuilds,
        "case-folded search only filters prepared rows and hides recents");
    require(client.localFile(0)==scope+"/50007.epub","indexed actions select the filtered snapshot row");
    opened=false;
    require(wait(client,[&] { client.open(0); }) && opened,"filtered index opens its freshly checked file");
    client.showDetail(10000);
    require(client.detailVisible() && client.detail()["bookId"].toInt()==10000,
        "unfiltered snapshot can open details outside search results");
    client.closeDetail(); client.searchDownloaded("");
    client.resetPresentationWork();
    const auto orderSurvivesRestart = [&] {
        Client restarted(endpoint,data);
        if (!waitForLibrary(restarted) || !waitForRecents(restarted) || restarted.localSort()!=client.localSort()) return false;
        const auto before=client.books(), after=restarted.books();
        if (before.size()!=after.size()) return false;
        for (int row=0; row<before.size(); ++row)
            if (before.at(row).toMap().value("bookId")!=after.at(row).toMap().value("bookId")) return false;
        return true;
    };
    client.setLocalSort("author");
    require(client.books().first().toMap()["bookId"].toInt()==10999 &&
            client.presentationWork().librarySorts==1 && client.presentationWork().localFileChecks==0 &&
            client.presentationWork().libraryBuilds==0,"author sort reuses prepared rows without checking files");
    require(orderSurvivesRestart(),"saved author order survives a restart for all 1000 books");
    client.setLocalSort("title");
    require(client.books().first().toMap()["bookId"].toInt()==10000,"title sort preserves original ordering semantics");
    require(orderSurvivesRestart(),"saved title order survives a restart for all 1000 books");
    client.setLocalSort("recent");
    require(client.books().first().toMap()["bookId"].toInt()==10007,"native recents determine recent ordering");
    require(orderSurvivesRestart(),"saved native recent order survives a restart for all 1000 books");

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("client",&client);
    engine.rootContext()->setContextProperty("screenWidth",600);
    engine.rootContext()->setContextProperty("screenHeight",800);
    int warnings=0;
    QObject::connect(&engine,&QQmlApplicationEngine::warnings,&engine,[&](const QList<QQmlError> &errors) { warnings+=errors.size(); });
    engine.load(QUrl("qrc:/Main.qml"));
    require(!engine.rootObjects().isEmpty(),"load production QML for 1000-book presentation checks");
    QObject *window=engine.rootObjects().first();
    QCoreApplication::processEvents(); QCoreApplication::processEvents();
    const auto catalog=window->findChild<QQuickItem *>("catalog");
    auto *library=static_cast<LibraryModel *>(client.bookModel());
    require(catalog && !window->findChild<QObject *>("coverCatalog") &&
            catalog->property("count").toInt()==1000 &&
            viewModel(catalog)==library,
            "downloads create only the list and bind the stable 1000-book model");
    const auto expectedBooks=client.books();
    auto checkLibraryOrder=[&] {
        require(client.bookModel()==library && library->rowCount()==expectedBooks.size(),"preserve the full library model");
        for (int i=0; i<expectedBooks.size(); ++i)
            if (library->idAt(i)!=expectedBooks[i].toMap()["bookId"].toInt()) require(false,"library book order changed");
    };
    checkLibraryOrder();
    int librarySignals=0, syncSignals=0;
    QObject::connect(&client,&Client::libraryChanged,&engine,[&] { ++librarySignals; });
    QObject::connect(&client,&Client::syncSummaryChanged,&engine,[&] { ++syncSignals; });
    client.books(); client.syncSummary(); client.recentBook(); client.resetPresentationWork();
    client.connectForSync(); client.setUiContext("settings");
    require(client.setDiagnosticLogging(true),"toggle diagnostics during notification isolation check");
    const QString log=client.diagnosticLogPath();
    require(QFile::rename(log,log+".held") && QFile::link(log+".held",log),"inject unsafe diagnostic log path");
    client.logDiagnostic("presentation check");
    require(!client.diagnosticError().isEmpty(),"diagnostic error publishes settings notification");
    require(QFile::remove(log) && QFile::rename(log+".held",log),"restore diagnostic log path");
    client.logDiagnostic("presentation restored");
    require(client.diagnosticError().isEmpty(),"diagnostic recovery clears settings error");
    require(!client.configure("http://not-allowed",""),"validation error changes only connection feedback");
    require(client.prepareUpdate() && client.busy(),"prepare OTA changes operation state");
    std::function<QQuickItem *(QQuickItem *)> findAction=[&](QQuickItem *parent) -> QQuickItem * {
        if (parent->objectName()=="bookAction-10007") return parent;
        for (auto child : parent->childItems()) if (auto found=findAction(child)) return found;
        return nullptr;
    };
    const auto action=findAction(qobject_cast<QQuickWindow *>(window)->contentItem());
    require(action && !action->property("enabled").toBool(),"busy disables the existing QML read action");
    client.cancelUpdate();
    require(!client.busy() && action->property("enabled").toBool(),"cancel OTA restores the QML action");
    window->setProperty("coverGrid",true); window->setProperty("coverGrid",false);
    QCoreApplication::processEvents();
    require(client.presentationWork()==Client::PresentationWork{} && librarySignals==0 && syncSignals==0,
        "feedback, diagnostics, UI context, view toggle and busy do zero library or sync work");
    require(window->property("uiMessage").value<QJSValue>().toVariant().toMap()["text"]==client.feedback()["text"],
        "isolated feedback notification updates the production QML message");
    std::printf("MEASURE: message_busy_context file_checks=0 library_builds=0 library_sorts=0 sync_builds=0 sync_sorts=0\n");

    {
        auto *model=client.bookModel(); int resets=0,updates=0;
        const int affected=model==nullptr ? -1 : static_cast<LibraryModel *>(model)->rowFor(10007);
        const auto resetConnection=QObject::connect(model,&QAbstractItemModel::modelReset,&engine,[&] { ++resets; });
        auto changed=QObject::connect(model,&QAbstractItemModel::dataChanged,&engine,[&](const QModelIndex &first,const QModelIndex &last,const QList<int> &roles) {
            require(first.row()==affected && last.row()==affected && !roles.isEmpty(),"status notification addresses one row and explicit roles"); ++updates;
        });
        const auto oldY=catalog->property("contentY");
        client.resetPresentationWork();
        ClientWorkerCheck::saveSyncMessage(client,"50007",uiMessage("previous_result_unavailable"));
        require(waitForRecents(client),"single-book result history completes");
        client.books(); client.syncSummary(); client.recentBook();
        const auto work=client.presentationWork();
        require(client.bookModel()==model && !resets && updates==1 && catalog->property("contentY")==oldY,
                "single-book status retains model, other delegates and scroll position");
        require(!work.libraryBuilds && !work.librarySorts && !work.syncBuilds && !work.syncSorts && work.localFileChecks==0 && work.bookUpdates==1 && work.syncUpdates==1,
                "single-book completion uses worker metadata and updates only its group among 1000 books");
        require(!work.indexBuilds && !work.indexVisits && !work.recentPasses && !work.recentVisits && !work.modelIndexVisits &&
            !work.modelSequenceVisits && !work.syncSnapshots && work.syncReconciliations==1,
            "status-only completion performs no whole-library index, recent, reconciliation or snapshot pass");
        QObject::disconnect(changed);

        auto record=ClientWorkerCheck::record(client,"50007"); client.resetPresentationWork();
        require(ClientWorkerCheck::save(client,"50007",record) && !client.presentationWork().recordWrites,"confirmed identical JSON skips writing");
        const auto path=scope+"/records/50007.json";
        require(QFile::rename(path,path+".held") && QDir().mkdir(path),"inject record commit failure");
        record["invalid"]=true;
        require(!ClientWorkerCheck::save(client,"50007",record),"record commit fails without a saved proof");
        ClientWorkerCheck::store(client,"50007",record);
        require(QDir().rmdir(path) && QFile::rename(path+".held",path),"restore record storage");
        require(ClientWorkerCheck::save(client,"50007",record) && client.presentationWork().recordWrites==2 &&
                QJsonDocument::fromJson(bytes(path)).object()==record,"memory equality after failed commit still writes and persists");
        record.remove("invalid"); require(ClientWorkerCheck::save(client,"50007",record),"restore valid record");
        require(QFile::remove(path) && ClientWorkerCheck::save(client,"50007",record),"missing confirmed JSON is recreated");
        auto moved=record; moved["bookId"]=10008; auto book=moved["book"].toObject(); book["id"]=10008; moved["book"]=book;
        ClientWorkerCheck::store(client,"50007",moved);
        require(ClientWorkerCheck::bookFiles(client,10007).isEmpty() && ClientWorkerCheck::bookFiles(client,10008).size()==2,"book index moves a file without duplicate entries");
        ClientWorkerCheck::publish(client);
        require(client.books().size()==999 && catalog->property("count").toInt()==999 && !window->findChild<QObject *>("coverCatalog"),"removing a book group updates the active list");
        ClientWorkerCheck::store(client,"50007",record); ClientWorkerCheck::publish(client);
        require(client.books().size()==1000 && ClientWorkerCheck::bookFiles(client,10007)==QStringList{"50007"},"book index and model recover original membership");
        client.setLocalSort("title"); client.searchDownloaded("Книга 0007");
        auto renamed=record; book=renamed["book"].toObject(); book["title"]=""; renamed["book"]=book;
        client.resetPresentationWork(); ClientWorkerCheck::store(client,"50007",renamed); ClientWorkerCheck::publish(client);
        require(client.books().isEmpty() && catalog->property("count").toInt()==0,"changing the title removes only the affected search result");
        client.searchDownloaded("");
        std::printf("MEASURE: title_move first_book=%d builds=%llu sorts=%llu\n",client.books().first().toMap()["bookId"].toInt(),
                     static_cast<unsigned long long>(client.presentationWork().libraryBuilds),static_cast<unsigned long long>(client.presentationWork().librarySorts));
        require(client.books().first().toMap()["bookId"].toInt()==10007 && !client.presentationWork().libraryBuilds && !client.presentationWork().librarySorts,
                "changed sort key moves one prepared book without sorting the library");
        ClientWorkerCheck::store(client,"50007",record); ClientWorkerCheck::publish(client); client.setLocalSort("recent");
        require(resets>0,"bulk filtering and sort changes use an anchored reset");
        // The model outlives this local signal counter.
        QObject::disconnect(resetConnection);
        const auto incremental=client.books(); const auto incrementalSync=client.syncSummary();
        ClientWorkerCheck::rebuild(client);
        require(client.books()==incremental && client.syncSummary()==incrementalSync,"incremental rows, order and counters match a fresh complete build");
        ClientWorkerCheck::publish(client);

        auto *syncModel=client.syncModel();
        const auto original=ClientWorkerCheck::record(client,"50007");
        auto updated=original;
        auto updatedBook=updated.value("book").toObject();
        const QString title="Prepared before notification";
        updatedBook["title"]=title;
        updated["book"]=updatedBook;
        const int previousLibrarySignals=librarySignals, previousSyncSignals=syncSignals;
        ClientWorkerCheck::store(client,"50007",updated);
        const auto preparedBooks=client.books();
        require(preparedBooks.at(affected).toMap().value("title")==title &&
                client.syncBookDetails("book:10007").value("title")==title &&
                librarySignals==previousLibrarySignals && syncSignals==previousSyncSignals,
                "reading both dirty projections yields current rows before the public notifications");
        ClientWorkerCheck::publish(client);
        require(librarySignals==previousLibrarySignals+1 && syncSignals==previousSyncSignals+1 &&
                client.bookModel()==model && client.syncModel()==syncModel,
                "early getters preserve both owed notifications and both model identities");
        ClientWorkerCheck::publish(client);
        require(librarySignals==previousLibrarySignals+1 && syncSignals==previousSyncSignals+1,
                "a second publication without changes emits no projection notifications");
        ClientWorkerCheck::store(client,"50007",original);
        ClientWorkerCheck::publish(client);
    }

    {
        client.setLocalSort("title"); client.searchDownloaded("");
        const auto originalA=ClientWorkerCheck::record(client,"50000"),originalC=ClientWorkerCheck::record(client,"50002");
        auto a=originalA,c=originalC; auto ab=a["book"].toObject(),cb=c["book"].toObject();
        ab["title"]="000 B"; cb["title"]="000 A"; a["book"]=ab; c["book"]=cb;
        for (bool reverse:{false,true}) {
            if (reverse) { ClientWorkerCheck::store(client,"50002",c); ClientWorkerCheck::store(client,"50000",a); }
            else { ClientWorkerCheck::store(client,"50000",a); ClientWorkerCheck::store(client,"50002",c); }
            ClientWorkerCheck::publish(client);
            const auto incremental=client.books();
            require(incremental[0].toMap().value("bookId").toInt()==10002 && incremental[1].toMap().value("bookId").toInt()==10000,
                "two changed books reach their common final order independently of insertion order");
            ClientWorkerCheck::rebuild(client);
            require(client.books()==incremental,"batched final rows and roles equal a fresh complete build");
            ClientWorkerCheck::store(client,"50000",originalA); ClientWorkerCheck::store(client,"50002",originalC); ClientWorkerCheck::publish(client);
        }
        auto settleLayout=[&] {
            QCoreApplication::processEvents();
            QCoreApplication::processEvents();
            QMetaObject::invokeMethod(catalog,"forceLayout");
        };
        auto topBook=[&] {
            QPair<int,double> result{0,catalog->height()};
            const auto content=catalog->property("contentItem").value<QQuickItem *>();
            if (!content) return result;
            for (auto row:content->childItems()) {
                if (!row->objectName().startsWith("book-")) continue;
                const double y=row->mapToItem(catalog,QPointF()).y();
                if (y+row->height()>0 && y<result.second) result={row->objectName().mid(5).toInt(),y};
            }
            return result;
        };
        settleLayout();
        require(QMetaObject::invokeMethod(catalog,"positionViewAtIndex",Q_ARG(int,400),Q_ARG(int,0)),"scroll before a bulk model reset");
        settleLayout();
        const auto anchor=topBook();
        require(anchor.first==library->idAt(400),"requested book is visibly at the top before the bulk reset");
        int consecutiveResets=0;
        const auto connection=QObject::connect(library,&QAbstractItemModel::modelReset,&engine,[&] { ++consecutiveResets; });
        ClientWorkerCheck::store(client,"50000",a); ClientWorkerCheck::store(client,"50002",c); ClientWorkerCheck::publish(client);
        ClientWorkerCheck::store(client,"50000",originalA); ClientWorkerCheck::store(client,"50002",originalC); ClientWorkerCheck::publish(client);
        QObject::disconnect(connection);
        require(consecutiveResets==2,"two model resets arrive before the event loop resumes");
        settleLayout();
        const bool preserved=until([&] { const auto row=topBook(); return row.first==anchor.first && qAbs(row.second-anchor.second)<1; });
        if (!preserved) {
            const auto current=topBook();
            std::fprintf(stderr,"anchor expected book=%d offset=%.2f; got row=%d book=%d offset=%.2f contentY=%.2f originY=%.2f\n",
                         anchor.first,anchor.second,library->rowFor(current.first),current.first,current.second,
                         catalog->property("contentY").toDouble(),catalog->property("originY").toDouble());
        }
        require(preserved,"back-to-back resets preserve the visible downloads book and its offset");
        client.setLocalSort("recent");
        require(QMetaObject::invokeMethod(window,"editConnection"),"open settings from downloads");
        require(until([&] { return !window->findChild<QObject *>("catalog"); }),"settings releases the downloads list");
        require(QMetaObject::invokeMethod(window,"back"),"back from settings restores downloads");
        require(until([&] { const auto restored=window->findChild<QQuickItem *>("catalog");
            return restored && restored->property("count").toInt()==1000 &&
                   viewModel(restored)==library && !window->findChild<QObject *>("coverCatalog");
        }),"return creates one downloads list with the same full model");
        checkLibraryOrder();
        require(QMetaObject::invokeMethod(window,"openSync"),"open sync for live group checks");
        window->setProperty("syncBookKey","book:10007");
        client.bookModel(); client.syncModel(); client.resetPresentationWork();
        for (int i=0;i<1000;++i) {
            const auto id=QString::number(50000+i); auto record=ClientWorkerCheck::record(client,id);
            auto status=record["syncStatus"].toObject(); status["profile"]=profile;
            status["at"]="2026-10-16T12:34:56Z"; record["syncStatus"]=status;
            ClientWorkerCheck::store(client,id,record); ClientWorkerCheck::publish(client);
        }
        const auto series=client.presentationWork();
        require(series.bookUpdates==1000 && series.syncReconciliations==1000 && !series.indexBuilds && !series.recentPasses &&
            !series.modelIndexVisits && !series.modelSequenceVisits && !series.modelSnapshots && !series.syncSnapshots,
            "1000 content-only updates reconcile 1000 groups without whole-library passes or list snapshots");
        std::printf("MEASURE: status_updates=1000 reconciliations=%llu index_visits=%llu recent_visits=%llu snapshots=%llu\n",
            static_cast<unsigned long long>(series.syncReconciliations),static_cast<unsigned long long>(series.indexVisits),
            static_cast<unsigned long long>(series.recentVisits),static_cast<unsigned long long>(series.syncSnapshots));
        require(window->property("selectedSyncBook").value<QJSValue>().toVariant().toMap()==client.syncBookDetails("book:10007"),
            "selected sync details refresh when content changes without changing aggregate counts");
        const auto selectedRecord=ClientWorkerCheck::record(client,"50007");
        auto moved=selectedRecord; auto movedBook=moved["book"].toObject();
        movedBook["id"]=10008; moved["book"]=movedBook; moved["bookId"]=10008;
        ClientWorkerCheck::store(client,"50007",moved); ClientWorkerCheck::publish(client);
        require(until([&] { return window->property("route")=="syncList" && window->property("syncBookKey").toString().isEmpty() &&
            window->findChild<QQuickItem *>("syncList") && !window->findChild<QQuickItem *>("syncDetails"); }),
            "removing the active sync group returns to the list and releases its detail page");
        ClientWorkerCheck::store(client,"50007",selectedRecord); ClientWorkerCheck::publish(client);
        client.setSyncFilter("waiting"); require(client.syncModel()->rowCount()>0,"sync proxy exposes the waiting category");
        client.setSyncFilter("invalid"); require(client.syncFilter()=="waiting","invalid sync filter is rejected");
        client.setSyncFilter("all"); require(client.syncModel()->rowCount()==1000,"sync proxy restores all groups");
        require(!client.syncBookDetails("book:10007").isEmpty() && client.syncBookDetails("missing").isEmpty(),"sync details use the group index");
    }
    client.showSyncFile(50000);
    require(client.detail()["pendingProgress"].toBool(),"original profile exposes its pending position");
    require(client.prepareUpdate(),"defer native recents while busy");
    profile="presentation-other"; client.refreshRecents();
    require(!client.historyAvailable() && client.recentBook().isEmpty() && !client.detail()["pendingProgress"].toBool() &&
            window->property("detailData").value<QJSValue>().toVariant().toMap()["pendingProgress"]==false,
        "profile change immediately clears old profile presentation even while busy");
    client.cancelUpdate(); client.refreshRecents(); require(waitForRecents(client),"history refresh completes");
    profile="default"; client.refreshRecents(); require(waitForRecents(client),"history refresh completes");
    client.closeDetail();
    const QString removed=scope+"/50007.epub";
    require(QFile::rename(removed,removed+".held"),"temporarily remove a cached test file");
    opened=false; client.openFile(50007);
    require(!opened,"fresh action checks reject a missing file before external refresh");
    client.refreshRecents(); require(waitForRecents(client),"history refresh completes");
    require(client.recentBook().isEmpty() && client.syncSummary()["attention"].toInt()>0,
        "external refresh observes missing files even with identical native recents");
    client.searchDownloaded("Книга 0007");
    require(client.books().size()==1 && client.books().first().toMap()["needsRepair"].toBool(),
        "missing book remains in the library with repair action");
    require(QFile::rename(removed+".held",removed),"restore cached test file");
    client.refreshRecents(); require(waitForRecents(client),"history refresh completes"); client.searchDownloaded("");
    require(client.recentBook()["fileId"].toInt()==50007,"external refresh restores available recent file");
    mode(removed,content+"changed size");
    client.refreshRecents(); require(waitForRecents(client),"history refresh completes"); client.searchDownloaded("Книга 0007");
    require(client.books().first().toMap()["needsRepair"].toBool(),"external size change invalidates cached file availability");
    mode(removed,content); client.refreshRecents(); require(waitForRecents(client),"history refresh completes"); client.searchDownloaded("");
    QObject::connect(&client,&Client::languageChanged,&engine,[&] {
        if (client.language()=="en") app.removeTranslator(&russian); else app.installTranslator(&russian);
        QLocale::setDefault(QLocale(client.language()=="en" ? "en" : "ru"));
        engine.retranslate();
    });
    const QString russianLabel=client.syncBooks().first().toMap()["label"].toString();
    require(client.setLanguage("en") && client.syncBooks().first().toMap()["label"].toString()!=russianLabel &&
            window->property("syncData").value<QJSValue>().toVariant().toMap()==client.syncSummary() && client.syncModel()->rowCount()==1000,
        "live language switch retranslates sync labels and the QML model");
    require(client.setLanguage("ru"),"restore Russian after cached language check");
    mode(root+"/fault.txt","");
    for (int i=0;i<3;++i) {
        const auto id=QString::number(50000+i); auto record=ClientWorkerCheck::record(client,id);
        record["bookId"]=i+1; auto book=record["book"].toObject(); book["id"]=i+1; record["book"]=book;
        require(ClientWorkerCheck::save(client,id,record),"bind three fixture records to catalog books");
    }
    client.resetPresentationWork();
    require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }) &&
            client.presentationWork().metadataVisits==3 && client.presentationWork().recordWrites==3,
            "initial catalog refresh visits and writes only three linked records among 1000 files");
    client.resetPresentationWork();
    require(wait(client,[&] { client.refresh(); }) && client.presentationWork().metadataVisits==3 && !client.presentationWork().recordWrites,
            "identical catalog metadata performs zero record writes");
    require(wait(client,[&] { client.showDetail(1); }),"load detailed metadata through the same file index");
    client.resetPresentationWork();
    require(wait(client,[&] { client.refreshDetail(); }) && client.presentationWork().metadataVisits==1 && !client.presentationWork().recordWrites,
            "identical detailed metadata also skips JSON writing");
    require(!warnings,"presentation checks produce no QML warnings");
    history={};
}

void tabNavigationChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    mode(fault, "features");
    Client client(endpoint, root+"/tab-navigation", nullptr, false);
    require(waitForLibrary(client), "load isolated library for tab navigation");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("client", &client);
    engine.rootContext()->setContextProperty("screenWidth", 600);
    engine.rootContext()->setContextProperty("screenHeight", 800);
    engine.load(QUrl("qrc:/Main.qml"));
    require(!engine.rootObjects().isEmpty(), "load QML for tab navigation");
    const auto window = engine.rootObjects().first();
    auto item = [window](const char *name) {
        const auto view = window->findChild<QQuickItem *>(QString::fromLatin1(name));
        require(view, name);
        return view;
    };
    auto click = [&](const char *name) { require(QMetaObject::invokeMethod(item(name), "clicked"), name); };
    const auto list=[&] { return item("catalog"); };
    const auto grid=[&] { return item("coverCatalog"); };
    auto *model=static_cast<LibraryModel *>(client.bookModel());
    auto checkView=[&](bool covers,const QVariantList &expected) {
        require(until([&] {
            const auto view=window->findChild<QQuickItem *>(covers ? "coverCatalog" : "catalog");
            return view && !window->findChild<QQuickItem *>(covers ? "catalog" : "coverCatalog") &&
                   viewModel(view)==model && model==client.bookModel() && view->property("count").toInt()==expected.size();
        }),"only the selected layout exists with the stable catalog model");
        for (int i=0;i<expected.size();++i)
            if (model->idAt(i)!=expected[i].toMap()["bookId"].toInt()) require(false,"catalog order changed between layouts");
    };
    const auto catalogQuery = QStringLiteral("Книга коллекции");
    const auto collectionQuery = QStringLiteral("Автор коллекции");
    const auto counts = [&] { return QJsonDocument::fromJson(bytes(root+"/requests.json")).object(); };
    const auto offsetFromOrigin = [](QQuickItem *view) {
        return view->property("contentY").toDouble() - view->property("originY").toDouble();
    };
    const auto scroll = [&](QQuickItem *view, int row, int offset) {
        require(QMetaObject::invokeMethod(view,"positionViewAtIndex",Q_ARG(int,row),Q_ARG(int,0)), "scroll test view to row");
        view->setProperty("contentY", view->property("contentY").toDouble() + offset);
        QCoreApplication::processEvents();
        return offsetFromOrigin(view);
    };
    const auto atOffset = [&](QQuickItem *view, double y) { return qAbs(offsetFromOrigin(view)-y) < 1; };

    require(wait(client, [&] { client.login(endpoint.toString(), "demo", "demo"); }), "log in for tab navigation");
    require(wait(client,[&] {
        client.showDetail(1);
        require(client.busy() && window->property("route")=="book" && !item("navigationButton")->isEnabled(),
                "detail request disables the navigation button while loading");
        auto *quick=qobject_cast<QQuickWindow *>(window);
        QKeyEvent back(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
        QCoreApplication::sendEvent(quick,&back);
        require(!client.detailVisible(),"hardware Back releases the card before its reply arrives");
    }) && window->property("route")=="list" && !client.detailVisible(),
            "late detail reply cannot reopen a card after Back");
    item("searchField")->setProperty("text", catalogQuery);
    require(wait(client, [&] {
        click("searchButton");
        require(client.busy() && !item("downloadsTab")->isEnabled() && !item("collectionsTab")->isEnabled(),
                "a pending catalog search disables tab switching");
    }) && wait(client, [&] { client.refresh(1, catalogQuery); }),
            "open the second page of a committed catalog search");
    QCoreApplication::processEvents();
    item("searchField")->setProperty("text", "catalog draft");
    const auto expected=client.books();
    checkView(false,expected);
    const double listOffset = scroll(list(), 3, 19);
    click("coverViewButton");
    checkView(true,expected);
    const double gridOffset = grid()->property("cellHeight").toDouble() + 21;
    require(until([&] { return grid()->isVisible() && !window->property("browseRestorePending").toBool() &&
                               grid()->property("contentHeight").toDouble() - grid()->height() > gridOffset; }),
            "wait until the second grid row is scrollable");
    grid()->setProperty("contentY", grid()->property("originY").toDouble() + gridOffset);
    require(listOffset > 100 && gridOffset > 100, "catalog list and grid both have a nonzero anchor");

    click("downloadsTab");
    item("searchField")->setProperty("text", "download filter");
    click("searchButton");
    item("searchField")->setProperty("text", "download draft");
    require(wait(client, [&] { click("collectionsTab"); }) && client.collectionsView(), "load collection list on first visit");
    require(wait(client, [&] { client.openCollection(12, "Общая библиотека"); }), "open the public collection");
    item("searchField")->setProperty("text", collectionQuery);
    require(wait(client, [&] { click("searchButton"); }) && wait(client, [&] { client.refresh(1, collectionQuery); }),
            "open the second page of a committed collection search");
    item("searchField")->setProperty("text", "collection draft");

    const auto beforeReturn = counts();
    click("catalogTab");
    require(!client.busy() && client.page() == 1 && client.catalogQuery() == catalogQuery && client.total() == 20,
            "return restores the catalog page and applied filter immediately");
    require(item("searchField")->property("text").toString() == "catalog draft", "return restores the unapplied catalog draft");
    const bool gridRestored = until([&] { return atOffset(grid(), gridOffset); });
    std::printf("TAB GRID: before=%.3f after=%.3f origin=%.3f height=%.3f content=%.3f visible=%d\n",
                gridOffset, offsetFromOrigin(grid()), grid()->property("originY").toDouble(),
                grid()->height(), grid()->property("contentHeight").toDouble(), grid()->isVisible());
    require(gridRestored, "return restores the catalog grid anchor");
    click("listViewButton");
    checkView(false,expected);
    require(until([&] { return atOffset(list(), listOffset); }), "return preserves the other catalog layout's list anchor");
    click("navigationButton");
    require(until([&] { return window->property("settings").toBool() && !window->findChild<QQuickItem *>("catalog"); }),
            "opening settings unloads the catalog");
    auto key=[&](Qt::Key code) {
        auto quick=qobject_cast<QQuickWindow *>(window);
        QKeyEvent press(QEvent::KeyPress,code,Qt::NoModifier), release(QEvent::KeyRelease,code,Qt::NoModifier);
        QCoreApplication::sendEvent(quick,&press); QCoreApplication::sendEvent(quick,&release); QCoreApplication::processEvents();
    };
    key(Qt::Key_Escape);
    require(until([&] { auto view=window->findChild<QQuickItem *>("catalog");
        return view && atOffset(view,listOffset) && !window->property("browseRestorePending").toBool();
    }) && item("searchField")->property("text").toString()=="catalog draft","Back restores the previous draft and book anchor");
    key(Qt::Key_PageDown);
    require(until([&] { return offsetFromOrigin(list())>listOffset+1; }),"restored focus handles hardware PageDown");
    scroll(list(),3,19);
    click("downloadsTab");
    require(client.localQuery() == "download filter" && item("searchField")->property("text").toString() == "download draft",
            "download search keeps the draft separate from the applied filter");
    click("collectionsTab");
    require(!client.busy() && client.collectionId() == 12 && client.page() == 1 && client.catalogQuery() == collectionQuery &&
            item("searchField")->property("text").toString() == "collection draft" && counts() == beforeReturn,
            "return restores a nested collection and all three switches avoid HTTP");

    require(wait(client, [&] { click("collectionsTab"); }) && client.collectionId() == 12 && client.page() == 1 &&
            client.catalogQuery() == collectionQuery && client.total() == 20 &&
            counts()["GET /api/v1/collections/12/books"].toInt() == beforeReturn["GET /api/v1/collections/12/books"].toInt()+1,
            "pressing the active collection tab updates its committed page and filter");
    click("catalogTab");
    mode(fault, "error");
    const auto beforeFailure = client.books();
    require(!wait(client, [&] { click("catalogTab"); }) && client.books() == beforeFailure && client.page() == 1 &&
            item("searchField")->property("text").toString() == "catalog draft" && atOffset(list(),listOffset),
            "failed refresh preserves the page, draft and scroll offset");

    mode(fault, "tabs_remove_anchor");
    require(wait(client, [&] { click("catalogTab"); }) && client.catalogQuery() == catalogQuery && client.page() == 1 &&
            client.books().size() == 9 && client.books()[3].toMap()["bookId"].toInt() == 18 &&
            until([&] { return atOffset(list(),listOffset); }),
            "refresh restores the offset against the next surviving ID when the anchor is removed");

    require(wait(client, [&] { client.logout(); }) && client.offlineOnly() && client.collections().isEmpty() &&
            client.localQuery().isEmpty() && item("searchField")->property("text").toString().isEmpty(),
            "sign-out clears both server results and the local query draft");
    mode(fault, "");
}

void syncCollectionNavigationChecks(const QUrl &endpoint,const QString &root,const QString &fault) {
    mode(fault,"features");
    Client client(endpoint,root+"/sync-collection",nullptr,false);
    require(waitForLibrary(client),"registry snapshot loaded");
    require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }),"login for sync collection navigation");
    require(wait(client,[&] { client.showDetail(1); }),"load book with collection links");
    client.selectFile(101);
    require(wait(client,[&] { client.downloadSelected(); }),"download EPUB for sync list");
    client.closeDetail(); client.showDownloaded(true); require(waitForRecents(client),"downloaded library ready");
    QQmlApplicationEngine engine; int warnings=0;
    QObject::connect(&engine,&QQmlApplicationEngine::warnings,&engine,[&](const QList<QQmlError> &errors) {
        for (const auto &error:errors) { ++warnings; std::fprintf(stderr,"%s\n",qPrintable(error.toString())); }
    });
    engine.rootContext()->setContextProperty("client",&client);
    engine.rootContext()->setContextProperty("screenWidth",600); engine.rootContext()->setContextProperty("screenHeight",800);
    engine.load(QUrl("qrc:/Main.qml")); require(!engine.rootObjects().isEmpty(),"load QML for sync collection navigation");
    auto window=qobject_cast<QQuickWindow *>(engine.rootObjects().first()); require(window,"sync navigation window");
    require(QMetaObject::invokeMethod(window,"openSync"),"open sync list"); window->setProperty("syncBookKey","book:1");
    client.showSyncFile(101);
    require(until([&] { return client.detailVisible(); }) && window->property("syncView").toBool(),"Sync opens About this book");
    std::function<QQuickItem *(QQuickItem *)> link=[&](QQuickItem *item) -> QQuickItem * {
        if (item->property("text").toString().endsWith("  ›") && item->isVisible()) return item;
        for (auto child:item->childItems()) if (auto found=link(child)) return found;
        return nullptr;
    };
    auto action=link(window->contentItem()); require(action,"card shows a collection link");
    require(wait(client,[&] { require(QMetaObject::invokeMethod(action,"clicked"),"click collection link"); }),"collection loads from sync card");
    require(client.collectionId()>0 && !client.detailVisible(),"collection replaces the card");
    require(until([&] {
        auto catalog=window->findChild<QQuickItem *>("catalog");
        return catalog && catalog->isVisible() && !window->findChild<QQuickItem *>("syncDetails");
    }) && !window->property("syncView").toBool() && !warnings,
            "collection opened from Sync is visible and the old Sync details are released without QML errors");
    mode(fault,"");
}

void staleFirstDownloadChecks(const QUrl &endpoint,const QString &root,const QString &fault) {
    mode(fault,"");
    Client client(endpoint,root+"/stale-first-download",nullptr,false);
    require(waitForLibrary(client),"registry snapshot loaded");
    require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }),"login with catalog file size");
    const auto count=[&](const char *route) { return QJsonDocument::fromJson(bytes(root+"/requests.json")).object()[route].toInt(); };
    const auto details=count("GET /api/v1/books/1");
    mode(fault,"audit_new_file");
    require(!wait(client,[&] { client.download(0); }) && client.canRetry(),"first download rejects a byte count changed after the catalog");
    require(wait(client,[&] { client.retry(); }) && count("GET /api/v1/books/1")>details && !client.localFile(0).isEmpty(),
            "Retry of a first download resolves current file metadata");
    mode(fault,"");
}

static void downloadJobChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto data = root + "/download-job";
    const auto previousPosition = position;
    const auto previousProfile = profile;
    const auto requests = [&](const char *route) {
        return QJsonDocument::fromJson(bytes(root + "/requests.json")).object()[route].toInt();
    };
    const auto *body = "GET /api/v1/books/files/101/download";
    const auto *metadata = "GET /api/v1/books/1";
    const auto *refresh = "POST /api/v1/auth/refresh";
    QString expectedPath;
    QJsonObject expectedRecord;
    mode(fault, "");
    {
        QList<bool> completed;
        Client client(endpoint, data, nullptr, false);
        require(waitForLibrary(client) && wait(client, [&] { client.login(endpoint.toString(), "demo", "demo"); }),
                "login for isolated download lifecycle");
        QObject::connect(&client, &Client::completed, &client, [&](const QString &operation, bool success) {
            if (operation == "download") completed.append(success);
        });
        require(wait(client, [&] { client.download(0); }) && waitForMaintenance(client) && waitForRecents(client) &&
                completed == QList<bool>{true}, "first download including progress restoration completes exactly once");
        client.showDownloaded(true);
        const auto initial = client.localFile(0);
        const auto initialBytes = bytes(initial);
        const auto scope = ClientWorkerCheck::scope(client);
        const auto recordPath = scope + "/records/101.json";
        const auto diskRecord = [&] { return QJsonDocument::fromJson(bytes(recordPath)).object(); };
        auto &executor = ClientWorkerCheck::executor(client);

        completed.clear();
        const int beforeBody = requests(body), beforeMetadata = requests(metadata), beforeRefresh = requests(refresh);
        mode(fault, "job_download401");
        client.download(0);
        require(waitForMarker(fault, "refresh_waiting") && client.downloading() &&
                client.downloadCancellable() && ClientWorkerCheck::sessionRestoreReply(client),
                "the 401 refresh is part of the cancellable download");
        client.cancelDownload();
        client.cancelDownload();
        require(completed == QList<bool>{false} && !client.busy() && !client.canRetry() && client.localFile(0) == initial,
                "double cancellation during refresh completes once and preserves the previous book");
        {
            WorkerGate gate(executor, &client);
            require(until([&] { return gate.entered->load(); }), "hold a replacement job before releasing the old refresh");
            client.download(0);
            require(until([&] { return bool(ClientWorkerCheck::task(client)); }), "new download reaches local validation");
            const auto nextTask = ClientWorkerCheck::task(client);
            mode(fault, "");
            require(until([&] { return !ClientWorkerCheck::sessionRestoreReply(client); }) &&
                    ClientWorkerCheck::task(client) == nextTask && !fileCancelled(nextTask) && client.downloading() &&
                    completed == QList<bool>{false}, "a late refresh cannot finish or cancel the newer download");
            require(wait(client, [&] { gate.open(); }) && completed == QList<bool>{false, true} &&
                    client.localFile(0) == initial && requests(body) == beforeBody + 2 &&
                    requests(metadata) == beforeMetadata + 2 && requests(refresh) == beforeRefresh + 1,
                    "the cancelled chain never retries its GET and the new job reuses the same file");
        }

        completed.clear();
        const int bodies = requests(body), details = requests(metadata), renewals = requests(refresh);
        mode(fault, "job_metadata401");
        client.download(0);
        require(waitForMarker(fault, "refresh_waiting"), "a metadata 401 starts session refresh");
        mode(fault, "hold_metadata");
        require(waitForMarker(fault, "metadata_waiting") && client.downloadCancellable(),
                "the metadata replay remains cancellable");
        client.cancelDownload();
        mode(fault, "");
        require(!client.busy() && completed == QList<bool>{false} && requests(body) == bodies &&
                requests(metadata) == details + 2 && requests(refresh) == renewals + 1,
                "aborting metadata replay sends no body request and completes once");

        mode(fault, "changed");
        for (bool changeProfile : {true, false}) {
            const auto before = completed.size();
            WorkerGate gate(executor, &client);
            require(until([&] { return gate.entered->load(); }), "hold previous-copy validation");
            client.download(0);
            require(until([&] { return bool(ClientWorkerCheck::task(client)); }) && completed.size() == before,
                    "no stale metadata callback can complete a later operation");
            auto latest = diskRecord();
            if (changeProfile) {
                profile = "changed-during-download";
            } else {
                latest["fixtureRevision"] = "newer local change";
                require(ClientWorkerCheck::save(client, "101", latest), "persist a newer record before delayed validation");
            }
            require(!wait(client, [&] { gate.open(); }) && completed.size() == before + 1 && !completed.last() &&
                    client.localFile(0) == initial && bytes(initial) == initialBytes &&
                    diskRecord() == latest && ClientWorkerCheck::record(client, "101") == latest,
                    "a stale download cannot replace a different profile or a newer local revision");
            profile = previousProfile;
        }
        expectedPath = initial;
        expectedRecord = diskRecord();
#ifdef BOOKORBIT_STORAGE_CHECK
        completed.clear();
        storageScope = scope;
        storageOld = initial;
        storageFaults = 0;
        storageFailure = StorageFailure::RecordDirectory;
        require(!wait(client, [&] { client.download(0); }) && waitForMaintenance(client) && storageFaults > 0 &&
                completed == QList<bool>{false} && client.localFile(0) == initial && bytes(initial) == initialBytes &&
                ClientWorkerCheck::record(client, "101") == expectedRecord,
                "an unconfirmed registry replacement keeps the old public copy and reports a single failure");
        storageFailure = StorageFailure::None;
        storageScope.clear();
        storageOld.clear();
        expectedRecord = diskRecord();
        expectedPath = scope + "/" + expectedRecord["filename"].toString();
        require(expectedPath != initial && QFile::exists(expectedPath) && bytes(expectedPath) != initialBytes &&
                !QDir(scope + "/transfers").entryList({"*.json"}).isEmpty(),
                "the replacement and journal remain available for startup reconciliation");
        auto &registry = ClientWorkerCheck::registry(client);
        const DownloadRegistry::Intent intent{"101", initial, profile, registry.generation(), registry.revision("101")};
        const auto metadata = registry.updateMetadata({{"id", 1}, {"coverVersion", "late"}},
                                                      DownloadRegistry::MetadataSource::Page);
        require(!metadata.ok() && metadata.changed.isEmpty() &&
                !registry.saveProgressIntent(intent, DownloadRecord::ApplyRemote{}, {}) &&
                diskRecord() == expectedRecord && client.localFile(0) == initial,
                "late metadata and progress cannot overwrite a replaced but unpublished record");
#endif
    }
    mode(fault, "");
    Client restarted(endpoint, data);
    require(waitForLibrary(restarted) && waitForMaintenance(restarted) && restarted.localFile(0) == expectedPath &&
            ClientWorkerCheck::record(restarted, "101") == expectedRecord &&
            digestFile(expectedPath) == expectedRecord["sha256"].toString().toLatin1() &&
            QDir(ClientWorkerCheck::scope(restarted) + "/transfers").entryList({"*.json"}).isEmpty(),
            "restart verifies the selected copy and retires only its reconciled journal");
    position = previousPosition;
}

#include "sync_recovery_check.h"
#include "sync_resume_check.h"
#include "catalog_page_check.h"
#include "sync_edition_check.h"
#include "zip_io_check.h"

static void syncIntentChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto previousPosition = position, previousProfile = profile;
    const QString first = "epubcfi(/6/2!/4/6/1)", second = "epubcfi(/6/2!/4/8/1)";
    const QString remote = "epubcfi(/6/2!/4/62/1)", changed = "epubcfi(/6/2!/4/82/1)";
    mode(fault, "progress_remote");
    position = "pbr:/webkit?##" + remote;
    Client client(endpoint, root + "/sync-intents", nullptr, false);
    require(waitForLibrary(client) && wait(client, [&] { client.login(endpoint.toString(), "demo", "demo"); }) &&
            wait(client, [&] { client.download(0); }) && waitForMaintenance(client), "download EPUB for single sync races");
    client.showDownloaded(true);
    const auto path = client.localFile(0);
    const auto original = bytes(path);
    auto &registry = ClientWorkerCheck::registry(client);
    const auto progress = [&] {
        return QJsonDocument::fromJson(bytes(registry.recordPath("101"))).object()["progress"].toObject();
    };
    const auto baseline = [&](const QString &base) {
        return QJsonObject{{"profile", profile}, {"localBase", base},
            {"remoteBase", QJsonObject{{"cfi", base}, {"pageNumber", QJsonValue::Null}, {"percentage", 40}}}};
    };
    const auto seed = [&](const QString &base, const QString &local) {
        auto record = registry.record("101");
        record.remove("syncStatus");
        record["progress"] = baseline(base);
        require(registry.saveRecord("101", record), "seed the last confirmed coordinates");
        position = "pbr:/webkit?##" + local;
    };
    const int writes = nativeAttempts, sent = progressPuts(root);
    {
        seed(first, second);
        bool modal = false;
        QObject observer;
        QObject::connect(&client, &Client::conflictChanged, &observer, [&] {
            modal = modal || client.progressConflict() || !client.conflictPositions().isEmpty();
        });
        client.showSyncFile(101);
        mode(fault, "hold_progress");
        client.syncFile(101);
        require(client.detailVisible() && waitForMarker(fault, "progress_waiting"),
                "pause GET before returning two competing coordinates to the open card");
        client.closeDetail();
        require(!wait(client, [&] { mode(fault, ""); }) && !client.detailVisible() && !modal && !client.progressConflict(),
                "a late conflict cannot reopen the dialog on a closed card");
        const auto saved = progress();
        require(saved["conflictLocal"] == second && saved["conflictRemote"].toObject()["cfi"] == remote &&
                saved["localBase"] == first && saved["remoteBase"].toObject()["cfi"] == first &&
                nativeAttempts == writes && progressPuts(root) == sent, "closed card leaves the conflict for individual review");
    }
    const auto conflict = progress();
    client.inspectConflict(101);
    require(until([&] { return !client.busy() && client.progressConflict() && client.conflictPositions().size() == 2; }),
            "reopen the saved conflict under the same reader profile");
    profile = "other-reader";
    client.refreshRecents();
    require(!client.progressConflict() && client.conflictPositions().isEmpty() && waitForRecents(client) &&
            !client.progressConflict() && progress() == conflict && nativeAttempts == writes && progressPuts(root) == sent,
            "switching profiles immediately closes the dialog and preserves the other reader's conflict");
    profile = previousProfile;
    client.refreshRecents();
    require(waitForRecents(client), "restore the original reader profile before intent checks");

    enum class Change { Profile, Position, Completed, Open, File, Account, Record, Dismiss };
    for (bool incoming : {true, false}) for (const auto change : {Change::Profile, Change::Position, Change::Completed,
            Change::Open, Change::File, Change::Account, Change::Record, Change::Dismiss}) {
        const bool choosing = change == Change::Dismiss;
        const auto base = incoming || choosing ? first : remote;
        const auto local = incoming && !choosing ? first : second;
        seed(base, local);
        mode(fault, "progress_remote");
        if (choosing) {
            require(!wait(client, [&] { client.syncFile(101); }) && client.progressConflict(),
                    "competing changes offer two coordinates");
            const auto revision = client.conflictRevision();
            mode(fault, "progress_other");
            require(!wait(client, [&] { client.resolveProgress(!incoming); }) && client.progressConflict() &&
                    client.conflictRevision() > revision && progress()["conflictRemote"].toObject()["cfi"] == changed &&
                    progressPuts(root) == sent && nativeAttempts == writes,
                    "a new remote coordinate invalidates either explicit choice and refreshes the conflict");
        }

        // The registry publishes the durable intent before handing control back to the sync job.
        QJsonObject expected;
        const QString field = incoming ? "pending" : "outgoing";
        const auto publish = registry.changed;
        registry.changed = [&](const QString &id, const QJsonObject &before, const QJsonObject &next, bool fileChanged) {
            publish(id, before, next, fileChanged);
            const auto intent = next["progress"].toObject();
            if (id != "101" || !expected.isEmpty() || !intent[field].isObject()) return;
            expected = intent;
            require(intent == progress() && intent["profile"] == previousProfile && intent["localBase"] == base &&
                    intent["remoteBase"].toObject()["cfi"] == base &&
                    intent[field].toObject()["cfi"] == (incoming ? (choosing ? changed : remote) : local) &&
                    (!incoming || intent["pendingLocal"] == local), "the selected intent is durable with its old baseline");
            switch (change) {
            case Change::Profile: profile = "changed-after-intent"; break;
            case Change::Position: position = "pbr:/webkit?##epubcfi(/6/2!/4/10/1)"; break;
            case Change::Completed: nativeCompleted = true; break;
            case Change::Open: nativeState = ReaderFileState::Open; break;
            case Change::File: {
                const auto stamp = fileStamp(path);
                auto modified = original;
                modified[modified.size()-1] ^= 1;
                require(saveDurable(path, modified).state == FileCommitState::Complete && fileStamp(path) != stamp,
                        "replace the EPUB with a same-size copy and a different file stamp");
                break;
            }
            case Change::Account: ClientWorkerCheck::changeAccount(client); break;
            case Change::Record: {
                auto newer = next;
                expected = baseline(changed);
                newer["progress"] = expected;
                require(registry.saveRecord(id, newer), "a newer revision replaces the just-published intent");
                break;
            }
            case Change::Dismiss: client.dismissConflict(); break;
            }
        };
        const bool success = wait(client, [&] {
            if (choosing) client.resolveProgress(!incoming);
            else client.syncFile(101);
        });
        registry.changed = publish;
        require(!success && !expected.isEmpty() && nativeAttempts == writes && progressPuts(root) == sent &&
                expected == progress() && registry.record("101")["progress"] == expected && (!choosing || !client.progressConflict()),
                "a change after the intent blocks both ABI entry and PUT and preserves the latest durable progress");
        profile = previousProfile;
        nativeState = ReaderFileState::Closed;
        nativeCompleted = false;
        if (change == Change::File) mode(path, original);
    }
    position = previousPosition;
    mode(fault, "");
}

static void syncAvailabilityChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto previousPosition = position;
    const auto data = root + "/sync-availability";
    const auto count = [&](const char *key) {
        return QJsonDocument::fromJson(bytes(root + "/requests.json")).object()[key].toInt();
    };
    const auto info = [&] { return count("GET /api/v1/app-info"); };
    const auto traffic = [&] {
        int total = 0;
        const auto counts = QJsonDocument::fromJson(bytes(root + "/requests.json")).object();
        for (auto it = counts.constBegin(); it != counts.constEnd(); ++it)
            if (it.key().contains("progress")) total += it.value().toInt();
        return total;
    };
    position = "pbr:/webkit?##epubcfi(/6/2!/4/62/1)";
    mode(fault, "progress_at_62");
    {
        Client seed(endpoint, data, nullptr, false);
        require(waitForLibrary(seed) && wait(seed, [&] { seed.login(endpoint.toString(), "demo", "demo"); }) &&
                wait(seed, [&] { seed.download(0); }) && wait(seed, [&] { seed.syncFile(101); }),
                "prepare a downloaded book with a confirmed baseline on a compatible server");
    }
    const int writes = nativeAttempts;
    QStringList reasons;
    for (const QByteArray failure : {"app_info_old", "app_info_missing", "app_info_error"}) {
        for (bool restore : {false, true}) {
            mode(fault, failure);
            const int checks = info(), requests = traffic(), pages = count("POST /api/v1/books/query");
            Client client(endpoint, data);
            require(waitForLibrary(client) && client.hasSavedSession() && !client.localFile(0).isEmpty(),
                    "download remains available before reconnecting");
            const auto path = ClientWorkerCheck::registry(client).recordPath("101");
            const auto progress = [&] { return QJsonDocument::fromJson(bytes(path)).object()["progress"].toObject(); };
            const auto baseline = progress();
            require(wait(client, [&] {
                if (restore) client.restoreSession();
                else client.login(endpoint.toString(), "demo", "demo");
            }) && client.authenticated() && info() == checks + 1 && count("POST /api/v1/books/query") == pages + 1 &&
                    !client.books().isEmpty() && !client.localFile(0).isEmpty(),
                    "login and session restoration check server features while leaving the catalog accessible");
            const auto beforeSync = info();
            require(!wait(client, [&] { client.syncFile(101); }) && !client.status().isEmpty() &&
                    client.authenticated() && traffic() == requests && progress() == baseline && nativeAttempts == writes,
                    "an unsupported or unverified server cannot read or write positions");
            if (failure == "app_info_old")
                require(client.status().contains("3.12.0") && client.status().contains("3.13.0"),
                        "the update message identifies the detected and minimum BookOrbit versions");
            if (!restore) {
                require(!reasons.contains(client.status()), "old server, absent feature and unavailable information have distinct messages");
                reasons.append(client.status());
            }
            if (failure == "app_info_error") {
                require(info() > beforeSync, "sync retries a failed app-info check before accessing progress");
                const int retried = info(), putsBefore = progressPuts(root);
                mode(fault, "");
                require(wait(client, [&] { client.syncFile(101); }) && client.sessionWarning().isEmpty() &&
                        info() > retried && traffic() == requests + 1 &&
                        progressPuts(root) == putsBefore && nativeAttempts == writes,
                        "a successful recheck enables one fresh GET without repeating the login or writing an equal position");
            }
        }
    }
    mode(fault, "");
    position = previousPosition;
}

static void progressTransportChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    using namespace ReadingProgress;
    using Reply = BookOrbitSession::JsonResult;
    BookOrbitSession session(endpoint, root + "/transport");
    auto response = [&](auto start) {
        std::optional<Reply> reply;
        start([&](const Reply &value) { reply = value; });
        require(until([&] { return reply.has_value(); }), "one progress transport call completed");
        return *reply;
    };
    auto get = [&](const QString &path) {
        return response([&](auto callback) {
            session.jsonRequest(path, {}, true, BookOrbitSession::JsonShape::Object, callback);
        });
    };
    mode(fault, "hold_app_info");
    bool stale = false;
    session.checkProgressSupport([&](UiMessage) { stale = true; });
    require(waitForMarker(fault, "app_info_waiting"), "delay an old connection's compatibility reply");
    auto other = endpoint;
    other.setHost(endpoint.host() == "127.0.0.1" ? "localhost" : "127.0.0.1");
    session.selectConnection(other, "demo");
    mode(fault, "app_info_old");
    std::optional<UiMessage> error;
    session.checkProgressSupport([&](UiMessage value) { error = value; });
    require(until([&] { return error.has_value(); }) && error->code == "server_upgrade_required" && !stale,
            "changing servers invalidates the previous feature check");
    mode(fault, "");
    session.selectConnection(endpoint, "demo");
    auto login = response([&](auto callback) {
        session.jsonRequest("/api/v1/auth/login", {{"username","demo"},{"password","demo"},{"clientKind","native"}},
                            false, BookOrbitSession::JsonShape::Object, callback);
    });
    require(login.ok() && session.acceptLogin(login.object), "log in to the transport fixture");
    error.reset();
    session.checkProgressSupport([&](UiMessage value) { error = value; });
    require(until([&] { return error.has_value(); }) && error->isEmpty() && !stale,
            "returning to a compatible server runs its own feature check");

    const int initial = progressPuts(root);
    QList<Write> writes;
    for (int id = 7101; id <= 7126; ++id)
        writes.append(Write{id, {{"cfi", "epubcfi(/6/2!/4/18/1)"}, {"percentage", 42}}, "1970-01-01T00:00:00.000Z"});
    auto send = [&] { return response([&](auto callback) { session.writeProgress(writes, callback); }); };
    require(!send().ok() && progressPuts(root) == initial, "26 writes cannot reach the server");
    writes.last().fileId = writes.first().fileId;
    writes.removeAt(1);
    require(!send().ok() && progressPuts(root) == initial, "duplicate files cannot reach the server");
    writes.last().fileId = 7126;
    mode(fault, "progress_mixed");
    const auto mixed = send();
    require(mixed.ok() && mixed.writes.size() == 25 && progressPuts(root) == initial + 1,
            "one PUT handles 25 unique file results");
    bool matched = true;
    for (int index = 0; index < writes.size(); ++index) {
        const auto result = mixed.writes.value(writes[index].fileId);
        matched &= result.status == (index % 2 ? Status::Superseded : Status::Saved);
        writes[index].editedAt = result.entry.editedAt;
    }
    require(matched, "match every saved and superseded outcome by file id");
    mode(fault, "progress_incomplete");
    const auto partial = send();
    const auto &last = writes.last();
    require(partial.ok() && partial.writes.value(last.fileId).status == Status::Uncertain &&
            partial.writes.value(writes.first().fileId).status == Status::Saved, "only the missing response remains uncertain");
    mode(fault, "");
    const auto fresh = get("/api/v1/reading-progress?fileId=" + QString::number(last.fileId));
    const auto confirmed = forFile(fresh.object, last.fileId);
    require(fresh.ok() && confirmed && confirmed->position["cfi"] == last.outgoing["cfi"] &&
            progressPuts(root) == initial + 2 && !stale, "recover the missing item by GET without replaying the batch");
}

static void syncRequestChecks(const QUrl &endpoint, const QString &root, const QString &fault) {
    const auto previousPosition = position;
    const auto data = root + "/sync-requests";
    const QString get = "GET /api/v1/reading-progress?fileId=101", put = "PUT /api/v1/reading-progress";
    const QString refresh = "POST /api/v1/auth/refresh";
    const auto order = [&] {
        QStringList result;
        for (const auto &entry : QJsonDocument::fromJson(bytes(root + "/request-order.json")).array()) {
            const auto route = entry.toString();
            if (route.contains("/api/v1/reading-progress") || route == refresh) result.append(route);
        }
        return result;
    };
    auto client = std::make_unique<Client>(endpoint, data, nullptr, false);
    mode(fault, "progress_remote");
    position = "pbr:/webkit?##epubcfi(/6/2!/4/62/1)";
    require(waitForLibrary(*client) && wait(*client, [&] { client->login(endpoint.toString(), "demo", "demo"); }) &&
            wait(*client, [&] { client->download(0); }), "agree on one EPUB position for single sync HTTP checks");
    const auto path = ClientWorkerCheck::registry(*client).recordPath("101");
    const auto progress = [&] { return QJsonDocument::fromJson(bytes(path)).object()["progress"].toObject(); };
    const int writes = nativeAttempts;
    const auto sync = [&](bool success) {
        const auto local = position;
        QList<bool> completed;
        QObject observer;
        QObject::connect(client.get(), &Client::completed, &observer, [&](const QString &operation, bool ok) {
            if (operation != "settings") completed.append(ok);
        });
        require(wait(*client, [&] { client->syncFile(101); }) == success && completed == QList<bool>{success} &&
                client->authenticated() && position == local && nativeAttempts == writes,
                "one terminal result without reader writes for a single outgoing sync");
        const auto saved = progress();
        require(ClientWorkerCheck::record(*client, "101")["progress"] == saved &&
                (!success || (!saved.contains("outgoing") && saved["localBase"] == nativeCfi(local) &&
                              saved["remoteBase"].toObject()["cfi"] == nativeCfi(local))),
                "disk and memory advance together only after a confirming read");
    };
    for (bool confirmation : {false, true}) {
        position = confirmation ? "pbr:/webkit?##epubcfi(/6/2!/4/10/1)" : "pbr:/webkit?##epubcfi(/6/2!/4/8/1)";
        mode(fault, confirmation ? "audit_confirm401" : "audit_read401");
        const auto start = order().size();
        sync(true);
        const auto expected = confirmation ? QStringList{get, put, get, refresh, get} : QStringList{get, refresh, get, put, get};
        require(order().mid(start) == expected, "401 retries only the rejected GET, before or after a single PUT");
    }
    int offset = 12;
    for (const QByteArray failure : {"uncertain_put", "lost_put_response", "progress_incomplete", "progress_saved_mismatch"}) {
        position = QString("pbr:/webkit?##epubcfi(/6/2!/4/%1/1)").arg(offset);
        offset += 2;
        const auto agreed = progress();
        const auto start = order().size();
        mode(fault, failure);
        sync(false);
        const auto pending = progress();
        require(order().mid(start) == QStringList{get, put} && pending["localBase"] == agreed["localBase"] &&
                pending["remoteBase"] == agreed["remoteBase"] && pending["outgoing"].toObject()["cfi"] == nativeCfi(position) &&
                client->syncBooks().value(0).toMap()["state"] == "uncertain",
                "an accepted PUT with uncertain response leaves the original baseline and the exact outgoing intent");
        client.reset();
        mode(fault, "");
        client = std::make_unique<Client>(endpoint, data);
        require(waitForLibrary(*client) && ClientWorkerCheck::record(*client, "101")["progress"] == pending &&
                client->hasSavedSession(), "restart restores the outstanding intent and account");
        if (failure == "lost_put_response") {
            mode(fault, "expired");
            require(!wait(*client, [&] { client->restoreSession(); }) && !client->hasSavedSession() &&
                    !client->authenticated() && order().mid(start) == QStringList{get, put, refresh} &&
                    progress() == pending && nativeAttempts == writes,
                    "401 during session restoration clears credentials and leaves the outstanding position intact");
            mode(fault, "");
            require(wait(*client, [&] { client->login(endpoint.toString(), "demo", "demo"); }),
                    "log in again to reconcile the accepted PUT");
        } else {
            require(wait(*client, [&] { client->restoreSession(); }), "restore a valid session before reconciliation");
        }
        sync(true);
        require(order().mid(start) == QStringList{get, put, refresh, get},
                "after restart a fresh GET confirms the accepted position without repeating the PUT");
    }
    enum class Renewal { Accepted, Rejected, RetryRejected };
    for (auto outcome : {Renewal::Accepted, Renewal::Rejected, Renewal::RetryRejected}) {
        const auto start = order().size();
        const auto agreed = progress();
        position = "pbr:/webkit?##epubcfi(/6/2!/4/16/1)";
        mode(fault, "job_progress401");
        client->syncFile(101);
        require(waitForMarker(fault, "refresh_waiting") && ClientWorkerCheck::sessionRestoreReply(*client),
                "pause session renewal after a progress GET returned 401");
        QStringList expected{get, refresh};
        if (outcome == Renewal::RetryRejected) {
            require(saveDurable(fault, "hold_progress").state == FileCommitState::Complete &&
                    waitForMarker(fault, "progress_waiting"), "pause the repeated GET after a successful refresh");
            expected.append(get);
        }
        const bool rejected = outcome != Renewal::Accepted;
        bool notified = false;
        QObject observer;
        QObject::connect(client.get(), &Client::connectionChanged, &observer, [&] {
            notified = client->authenticated() == !rejected && client->hasSavedSession() == !rejected;
        });
        nativeState = ReaderFileState::Open;
        require(!wait(*client, [&] {
            require(saveDurable(fault, rejected ? "expired" : "").state == FileCommitState::Complete,
                    "release the paused response atomically with the selected outcome");
        }) && notified && client->authenticated() == !rejected && client->hasSavedSession() == !rejected &&
                order().mid(start) == expected && progress() == agreed && nativeAttempts == writes,
                "a reader change still publishes the session outcome without any further retry or position write");
        nativeState = ReaderFileState::Closed;
        mode(fault, "");
        if (outcome == Renewal::Rejected)
            require(wait(*client, [&] { client->login(endpoint.toString(), "demo", "demo"); }),
                    "restore a valid session before the retry rejection check");
    }
    require(wait(*client, [&] { client->login(endpoint.toString(), "demo", "demo"); }),
            "restore the account after a failed retry");
    position = "pbr:/webkit?##epubcfi(/6/2!/4/26/1)";
    const auto agreed = progress();
    mode(fault, "progress_other");
    sync(false);
    require(client->progressConflict() && progress()["conflictRemote"].toObject()["cfi"] == "epubcfi(/6/2!/4/82/1)",
            "prepare a local choice against another device's position");
    const auto revision = client->conflictRevision();
    const auto start = order().size();
    mode(fault, "progress_superseded");
    require(!wait(*client, [&] { client->resolveProgress(true); }) && client->progressConflict() &&
            client->conflictRevision() > revision && order().mid(start) == QStringList{get, put, get} && nativeAttempts == writes,
            "a superseded local choice triggers a fresh comparison and no automatic second PUT");
    const auto conflict = progress();
    require(conflict["localBase"] == agreed["localBase"] && conflict["remoteBase"] == agreed["remoteBase"] &&
            conflict["conflictLocal"] == nativeCfi(position) && !conflict.contains("outgoing") &&
            conflict["conflictRemote"].toObject()["cfi"] == "epubcfi(/6/2!/4/88/1)",
            "the superseding position replaces the stale choice while retaining the last agreed baseline");
    client->dismissConflict();
    client.reset();
    mode(fault, "");
    Client restarted(endpoint, data);
    require(waitForLibrary(restarted) && ClientWorkerCheck::record(restarted, "101")["progress"] == conflict,
            "deferred conflict survives restart");
    restarted.inspectConflict(101);
    require(until([&] { return !restarted.busy() && restarted.progressConflict(); }) &&
            restarted.conflictPositions().size() == 2 && order().mid(start) == QStringList{get, put, get},
            "both revised choices remain available offline without a repeated request");
    position = previousPosition;
}

static void checkProgressCacheShutdown(const QString &root) {
    const auto epub = root + "/plain.epub", fb2 = root + "/cached.fb2";
    mode(fb2, R"(<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"><body><section><p>Text</p></section></body></FictionBook>)");
    const QString point = "epubcfi(/6/2!/4/2/1:3)";
    static std::atomic_int warnings{0};
    static QtMessageHandler previous;
    previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &context, const QString &message) {
        if (type == QtWarningMsg || type == QtCriticalMsg) ++warnings;
        if (previous) previous(type, context, message);
        else std::fprintf(stderr, "%s\n", qPrintable(message));
    });
    for (bool cancel : {false, true, false, true}) {
        QSemaphore ready;
        int destroyed = 0;
        bool warm = false, delivered = false;
        FileExecutor files;
        auto task = files.submit(&files, [&](const FileCancellation &token) {
            const auto [epubTimer, fb2Timer] = progressCacheTimers();
            const auto snapshot = fb2Index(fb2);
            warm = epubTimer && fb2Timer && snapshot && epubPosition(epub, point, nullptr);
            clearProgressCaches();
            warm = warm && !epubTimer->isActive() && !fb2Timer->isActive() && !progressWork().cachedBooks &&
                   bookCfi(fb2, "pbr:/word?page=0", snapshot) == "epubcfi(/6/2!/4/2/2/1:0)" &&
                   fb2Index(fb2) != snapshot && epubPosition(epub, point, nullptr) &&
                   progressWork().packages == 2 && progressWork().fb2Parses == 2;
            if (warm) {
                for (auto *timer : {epubTimer, fb2Timer}) {
                    warm = warm && timer->isActive() && timer->interval() > 119000 && timer->interval() <= 120000;
                    QObject::connect(timer, &QObject::destroyed, [&, owner = timer->thread()] {
                        if (owner == QThread::currentThread() && owner->loopLevel() > 0) ++destroyed;
                    });
                }
            }
            ready.release();
            if (cancel) while (!fileCancelled(token)) QThread::msleep(1);
            return true;
        }, [&](bool, bool) { delivered = true; });
        require(ready.tryAcquire(1, 10000) && warm && (cancel || until([&] { return delivered; })),
                "account reset evicts both formats, retains the active FB2 snapshot and rearms both 120-second timers");
        files.stop();
        files.stop();
        QCoreApplication::sendPostedEvents(&files);
        require(task->load() && delivered == !cancel && destroyed == 2 &&
                !files.submit(&files, [](const FileCancellation &) { return true; }, [](bool, bool) {}),
                "shutdown drains work and destroys both timers in their live owner thread before rejecting further work");
    }
    qInstallMessageHandler(previous);
    require(!warnings.load(), "repeated idle and cancelled progress cache shutdown produces no Qt warnings");
}

static qint64 rss(const QByteArray &name) {
#ifdef Q_OS_LINUX
    QFile status("/proc/self/status"); if (!status.open(QIODevice::ReadOnly)) return -1;
    for (const auto &line:status.readAll().split('\n'))
        if (line.startsWith(name+':')) return line.simplified().split(' ')[1].toLongLong();
    return -1;
#else
    Q_UNUSED(name)
    struct rusage usage{}; getrusage(RUSAGE_SELF,&usage); return usage.ru_maxrss/1024;
#endif
}

// Each measurement starts a fresh process. Times for hot paths exclude parsing.
static int measureProgress(const QString &operation, const QString &path, int paragraphs) {
    QJsonObject report{{"operation", operation}, {"fixture", QFileInfo(path).fileName()},
                       {"file_bytes", QFileInfo(path).size()}, {"start_rss_kib", rss("VmRSS")}};
    QElapsedTimer clock;
    if (operation == "fb2") {
        clock.start();
        const auto snapshot = fb2Index(path);
        report["parse_ns"] = clock.nsecsElapsed();
        report["parse_peak_kib"] = rss("VmHWM");
        report["index_bytes"] = progressWork().fb2IndexBytes;
        if (!snapshot) return 1;
        if (paragraphs > 0) {
            const auto point = [](int i) { return QString("epubcfi(/6/2!/4/2/%1/1:1)").arg(i * 2); };
            const auto range = QString("epubcfi(/6/2!/4/2,/2/1:1,/%1/1:2)").arg(paragraphs * 2);
            const QStringList points{point(1), point(paragraphs / 2), point(paragraphs), range};
            constexpr int repeats = 25;
            clock.restart();
            for (int i = 0; i < repeats; ++i) for (const auto &cfi : points) {
                QString resolved;
                if (!bookPosition(path, cfi, nullptr, &resolved, nullptr, nullptr, nullptr, snapshot) ||
                    resolved != (cfi == range ? points.first() : cfi)) return 1;
            }
            report["series_ns"] = clock.nsecsElapsed();
            report["coordinates"] = repeats * points.size();
            report["paragraph_visits"] = qint64(progressWork().fb2ParagraphVisits);
            report["ancestor_scan_ns"] = qint64(progressWork().fb2SearchNanos);
        }
    } else {
        const bool preview = operation == "epub-context";
        if (!preview && operation != "epub-point") return 2;
        const QString point = "epubcfi(/6/2!/4/4/1:3)";
        QVariantMap context;
        const auto read = [&] { return epubPosition(path, point, nullptr, nullptr, preview ? &context : nullptr); };
        clock.start();
        if (!read()) return 1;
        report["cold_ns"] = clock.nsecsElapsed();
        constexpr int repeats = 50;
        clock.restart();
        for (int i = 0; i < repeats; ++i) if (!read()) return 1;
        report["series_ns"] = clock.nsecsElapsed();
        report["coordinates"] = repeats;
        if (progressWork().chapters != 1 || (preview && (context["chapter"] != "Chapter" ||
            !context["excerpt"].toString().startsWith(QStringLiteral("🚀 first line next"))))) return 1;
    }
    report["peak_rss_kib"] = rss("VmHWM");
    std::puts(QJsonDocument(report).toJson(QJsonDocument::Compact).constData());
    return 0;
}

static void contentAndStampChecks(const QString &root) {
    const auto cancelled = std::make_shared<std::atomic_bool>(true);
    for (const auto *format : {"epub", "kepub"}) {
        require(validContent(root + "/plain.epub", format) && !validContent(root + "/truncated_zip.epub", format) &&
                !validContent(root + "/ordinary_zip.epub", format) && !validContent(root + "/plain.epub", format, cancelled),
                "EPUB and KEPUB require a complete, uncancelled book container");
    }
    const auto directory = root + "/stamp";
    require(QDir().mkpath(directory), "create the identity fixture");
    const auto path = directory + "/book";
    // One blank page with an uncompressed PDF 1.5 cross-reference stream.
    const auto streamPdf = QByteArray("%PDF-1.5\n"
        "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n"
        "2 0 obj\n<< /Type /Pages /Count 1 /Kids [3 0 R] >>\nendobj\n"
        "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] >>\nendobj\n"
        "4 0 obj\n<< /Type /XRef /Size 5 /Root 1 0 R /W [1 4 2] /Length 35 >>\nstream\n") +
        QByteArray::fromHex("0000000000ffff01000000090000010000003a00000100000073000001000000ba0000") +
        "\nendstream\nendobj\nstartxref\n186\n%%EOF\n";
    mode(path, streamPdf);
    require(validContent(path, "pdf") && !validContent(path, "pdf", cancelled),
            "a binary PDF cross-reference stream and cancellation are supported");
    for (const auto &data : {QByteArray("%PDF-1.6"), QByteArray("%PDF-1.6\n%%EOF\n"),
                             QByteArray(streamPdf).replace("186\n", "999\n"),
                             QByteArray(streamPdf).replace("/XRef", "/Page")}) {
        mode(path, data);
        require(!validContent(path, "pdf"), "PDF headers and incorrect cross-reference streams are rejected");
    }
    const QList<QPair<QString, QByteArray>> samples{
        {"docx", QByteArray::fromHex("504b0304")}, {"cbz", QByteArray::fromHex("504b0304")},
        {"djvu", "AT&TFORM"}, {"fb2", "<FictionBook><body/></FictionBook>"}, {"txt", "Text"}};
    for (const auto &[format, data] : samples) {
        mode(path, data);
        require(validContent(path, format) && !validContent(path, format, cancelled),
                "other formats keep their previous content and cancellation checks");
        mode(path, format == "txt" ? "" : "invalid");
        require(!validContent(path, format), "empty text and invalid format signatures are rejected");
    }
    mode(path, "old");
    QFile held(path);
    const auto stamp = fileStamp(path);
    require(stamp.valid && held.open(QIODevice::ReadOnly) && fileStamp(held.handle()) == stamp,
            "a regular file and its open descriptor agree");
    require(!fileStamp(directory).valid && !fileStamp(-1).valid && QFile::link(path, directory + "/alias") &&
            !fileStamp(directory + "/alias").valid && QFile::link(directory, root + "/linked-directory") &&
            !fileStamp(root + "/linked-directory/book").valid,
            "directories, symlinks, invalid handles and noncanonical parents cannot prove a file identity");
    require(saveDurable(path, "new", &stamp).state == FileCommitState::Complete && held.readAll() == "old" &&
            fileStamp(held.handle()).inode == stamp.inode && fileStamp(held.handle()) != fileStamp(path) &&
            saveDurable(path, "stale", &stamp).state == FileCommitState::FailedBeforeReplace && bytes(path) == "new",
            "a descriptor retains its original inode, and its stale stamp cannot replace the new name");
}

static void cfiIndirectionChecks(const QString &root) {
    const auto unicode=root+"/unicode.epub", gap=root+"/empty_chunk.epub";
    const QString ref="/6/2[chapter-ref]";
    const auto point=[&](const QString &step,const QString &path) {
        return "epubcfi("+ref+step+"!/4/2[p]"+path+")";
    };
    for (const auto &suffix:QStringList{"/1:1","/1:3","/1,:1,:3"}) {
        const auto valid=point("",suffix);
        PositionInfo resolved;
        require(epubPosition(unicode,valid,nullptr,nullptr,nullptr,&resolved) && resolved.chapter==0 &&
                resolved.offset==QStringLiteral("Test").size()+(suffix=="/1:3" ? 3 : 1) &&
                sameEpubPosition(unicode,valid,QString(valid).remove("[chapter-ref]").remove("[p]"),true),
                "R03 itemref ID and UTF-16 offsets identify the same text and range");
        for (const auto &step:QStringList{"/1","/1:0","/1:1","/3:0","/2","^!","/1[chapter-ref]"}) {
            const auto invalid=point(step,suffix);
            require(!epubPosition(unicode,invalid,nullptr,nullptr,nullptr,&resolved) && resolved.chapter==-1 &&
                    !sameEpubPosition(unicode,invalid,valid),"R03 reject a non-element transition without publishing a position");
        }
    }
    for (const auto &step:QStringList{"/1:2","/1,:1,:2","/1,:2,:3","/1:5","/1:0^,","/1:1[bad^]]"})
        require(!epubPosition(unicode,point("",step),nullptr),"R03 reject split pairs, bad offsets and unsupported escapes");
    const auto left=point("","/1:0"),right=point("","/3:0");
    require(epubPosition(gap,left,nullptr) && epubPosition(gap,right,nullptr) &&
            !sameEpubPosition(gap,left,right) && !epubPosition(gap,point("/1:0","/1:0"),nullptr),
            "R03 valid gaps inside the linked document preserve distinct logical positions");
}

int main(int argc,char **argv) {
    if (qEnvironmentVariableIsSet("BOOKORBIT_SYNC_CHECK")) {
#ifdef BOOKORBIT_ARM_AUDIT
        qputenv("QT_PLUGIN_PATH", "/ebrmain/plugins");
        QCoreApplication app(argc, argv);
#else
        QGuiApplication app(argc, argv);
#endif
        ProgressCacheScope progressCaches;
        require(argc == 3, "isolated recovery test directory and fault file supplied");
        const QUrl endpoint(qEnvironmentVariable("BOOKORBIT_TEST_ENDPOINT", "http://host.containers.internal:8766"));
        const QString root = QString::fromLocal8Bit(argv[1]), fault = QString::fromLocal8Bit(argv[2]);
        const auto scenario = qEnvironmentVariable("BOOKORBIT_SYNC_CHECK");
        if (scenario == "zip_io") zipIoChecks(root);
        else if (scenario == "cfi") cfiIndirectionChecks(root);
        else if (scenario == "transitions") journalTransitionChecks();
        else if (scenario == "edition") syncEditionChecks(endpoint, root, fault);
        else if (scenario == "resume") syncResumeChecks(endpoint, root, fault);
        else if (scenario == "catalog") catalogPageChecks(endpoint, root, fault);
        else syncRecoveryChecks(endpoint, root, fault, scenario);
        return 0;
    }
    QGuiApplication app(argc,argv);
    ProgressCacheScope progressCaches;
    if (argc == 5 && QByteArray(argv[1]) == "--measure-progress")
        return measureProgress(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]), QByteArray(argv[4]).toInt());
    if (argc==4 && QString::fromLocal8Bit(argv[1])=="--epub-memory") {
        const auto before=rss("VmRSS");
        const auto path=QString::fromLocal8Bit(argv[2]); double percent=0;
        const bool ok=epubPosition(path,"epubcfi(/6/2!/4/2/1:3)",&percent);
        const auto peak=rss("VmHWM");
        std::printf("MEASURE: %s accepted=%d rss_start_kib=%lld peak_rss_kib=%lld delta_peak_kib=%lld\n",
            qPrintable(QFileInfo(path).fileName()),ok,static_cast<long long>(before),static_cast<long long>(peak),static_cast<long long>(peak-before));
        require(ok==(QString::fromLocal8Bit(argv[3])=="1"),"working budget result matches expected coordinate/estimate support");
        require(before>0 && peak>=before && peak-before<64*1024,"transient RSS stays below the host regression ceiling");
        return 0;
    }
    QTranslator russian;
    require(russian.load(":/translations/bookorbit_ru.qm"), "Russian translation catalog loaded");
    app.installTranslator(&russian);
    QLocale::setDefault(QLocale("ru"));
    require(argc==3,"data directory and fault file supplied");
    require(QImageReader::supportedImageFormats().contains("svg"),"SVG icon decoder is installed");
    const QString root=QString::fromLocal8Bit(argv[1]),fault=QString::fromLocal8Bit(argv[2]);
    const auto fixture=[&](const QString &name) { return root+"/"+name+".epub"; };
    const QString text = QStringLiteral("abc🚀  first   line  next") + QString(170, 'x');
    for (int offset : {0, 3, 5, 7, 11, 19, 21}) {
        QVariantMap preview;
        const auto locator = QString("epubcfi(/6/2!/4/4/1:%1)").arg(offset);
        require(epubPosition(fixture("preview"), locator, nullptr, nullptr, &preview) &&
                preview["chapter"] == "Chapter" && preview["excerpt"] == text.mid(offset, 160).simplified(),
                "bounded excerpt preserves UTF-16 offsets, CDATA, whitespace and inline elements");
    }
    const QString point="epubcfi(/6/2!/4/2/1:3)";
    for (const auto &name:QStringList{"plain","doctype","comment","cdata","unicode","whitespace"})
        require(epubPosition(fixture(name),point,nullptr),"resolve logical text chunk including safe DOCTYPE and UTF-16");
    for (const auto &name:QStringList{"plain","comment","cdata","unicode"}) {
        require(epubPosition(fixture(name),"epubcfi(/6/2!/4/2/1:4)",nullptr),"accept end of logical text chunk");
        require(!epubPosition(fixture(name),"epubcfi(/6/2!/4/2/1:5)",nullptr),"reject offset beyond complete chunk");
    }
    require(epubPosition(fixture("empty_chunk"),"epubcfi(/6/2!/4/2/1:0)",nullptr) &&
            epubPosition(fixture("empty_chunk"),"epubcfi(/6/2!/4/2/3:0)",nullptr),"resolve empty chunks on both sides of an element");
    require(!epubPosition(fixture("empty_chunk"),"epubcfi(/6/2!/4/2/5:0)",nullptr),"reject nonexistent logical chunk");
    for (const auto &name:QStringList{"external","entities","internal","deep"})
        require(!epubPosition(fixture(name),point,nullptr),"reject external identifiers, subsets and excessive depth");
    const QString asserted="epubcfi(/6/2[chapter-ref]!/4/2[p]/1:3)";
    require(sameEpubPosition(fixture("plain"),point,asserted),"validated ID assertions preserve position identity");
    require(!epubPosition(fixture("plain"),"epubcfi(/6/2[chapter-ref]/1:0!/4/2[p]/1:3)",nullptr),
            "an empty text step inside itemref cannot address the linked document");
    require(!sameEpubPosition(fixture("plain"),point,"epubcfi(/6/2[wrong]!/4/2/1:3)"),"wrong assertions never compare equal");
    require(sameEpubPosition(fixture("plain"),"epubcfi(/6/2!/4/2/1)","epubcfi(/6/2!/4/2/1:0)"),"implicit offset equals explicit zero");
    const QString range="epubcfi(/6/2!/4/2/1,:0,:3)",otherRange="epubcfi(/6/2!/4/2/1,:0,:4)";
    require(sameEpubPosition(fixture("plain"),range,otherRange) &&
            !sameEpubPosition(fixture("plain"),range,otherRange,true),"position comparison and complete range comparison stay distinct");
    double percentage=0;
    require(epubPosition(fixture("unrelated"),point,nullptr) && !epubPosition(fixture("unrelated"),point,&percentage),
            "unrelated malformed chapter does not invalidate a target locator");
    require(validEpub(fixture("plain")) && validEpub(fixture("doctype")),"validate EPUB container and resources");
    contentAndStampChecks(root);
    for (const auto &name:QStringList{"missing_container","missing_opf","missing_spine","ordinary_zip","truncated_zip"})
        require(!validEpub(fixture(name)),"reject invalid EPUB structure before replacement");
    resetProgressWork(); PositionInfo resolved;
    require(epubPosition(fixture("cache"),point,nullptr,nullptr,nullptr,&resolved) && progressWork().lengthPasses==0,
            "coordinate validation parses only the target chapter before choosing an action");
    require(positionEstimate(fixture("cache"),resolved,&percentage),"chosen action calculates chapter offsets once");
    const auto cacheWork=progressWork();
    require(cacheWork.packages==1 && cacheWork.chapters==1 && cacheWork.lengthReads==11 && cacheWork.lengthPasses==1,"first estimate builds one package and streams eleven remaining chapter lengths");
    require(epubPosition(fixture("cache"),"epubcfi(/6/24!/4/2/1:100)",&percentage) &&
            progressWork().packages==1 && progressWork().lengthPasses==1 && progressWork().chapters==2,
            "second position reuses the package and lengths, parsing only its target DOM");
    const auto cachePath=fixture("cache"); const auto cacheBytes=bytes(cachePath);
    mode(cachePath,cacheBytes);
    require(!positionEstimate(cachePath,resolved,&percentage),"same-size rewrite rejects coordinates resolved against an older identity");
    require(epubPosition(cachePath,point,&percentage) && progressWork().packages==2 && progressWork().lengthPasses==2,
            "changed file rebuilds the EPUB index");
    require(QFile::rename(cachePath,cachePath+".held"),"move the indexed inode aside");
    mode(cachePath,cacheBytes);
    require(epubPosition(cachePath,point,&percentage) && progressWork().packages==3,"atomic replacement also invalidates the index");
    require(QFile::remove(cachePath+".held"),"remove superseded cache fixture");
    for (const auto &name:QStringList{"plain","doctype","comment","cdata","unicode"})
        require(epubPosition(fixture(name),point,&percentage),"exercise one-slot book cache");
    require(progressWork().cachedBooks<=1 && progressWork().cachedBytes<=16*1024*1024 && progressWork().cachedNodes<=100000 && progressWork().evictions>0,
            "cache enforces book, memory and DOM-node limits");
    expireEpubCache(); require(!progressWork().cachedBooks,"idle lifetime releases cached books");
    {
        FileCancellationScope cancelled(std::make_shared<std::atomic_bool>(true));
        require(!epubPosition(cachePath,point,&percentage),"cancelled index construction cannot produce a position");
    }
    clearProgressCaches();
    checkProgressCacheShutdown(root);
    for (bool known:{false,true}) for (bool local:{false,true}) for (bool remote:{false,true}) {
        const auto expected=local!=remote ? (local ? SyncDecision::Upload : SyncDecision::ApplyRemote) :
            known && !local ? SyncDecision::Unchanged : SyncDecision::Conflict;
        require(decideSync(known,local,remote)==expected,"pure three-way decision matrix");
    }

    const QUrl endpoint(qEnvironmentVariable("BOOKORBIT_TEST_ENDPOINT"));
    require(endpoint.isValid() && !endpoint.host().isEmpty(),"isolated endpoint provided");
    {
        const auto data=root+"/unsupported-preferences";
        const auto path=data+"/preferences.json";
        const QJsonObject unsupported{{"language","xx"},{"localSort","rating"},
                                      {"downloadDirectory","/mnt/ext1/system"},{"diagnosticLogging","true"}};
        require(writeObject(path,unsupported),"seed unsupported preference values");
        Client fallback(endpoint,data);
        require(waitForLibrary(fallback) && fallback.language()=="system" && fallback.localSort()=="recent" &&
                fallback.downloadDirectory()==ClientWorkerCheck::scope(fallback) && !fallback.diagnosticLogging() &&
                readObject(path)==unsupported,"invalid preferences use safe defaults without rewriting the file");
    }
    const QString firstRunRoot=root+"/first-install/applications/bookorbit";
    require(!QFileInfo::exists(firstRunRoot),"first-install data directory is absent");
    Client firstRun(endpoint,firstRunRoot); require(waitForLibrary(firstRun),"registry snapshot loaded");
    require(QFileInfo(firstRunRoot).isDir() &&
            QFileInfo(firstRun.downloadDirectory()+"/records").isDir() && firstRun.status().isEmpty(),
            "first launch creates data directory and account records recursively");
    require(firstRun.setDiagnosticLogging(true),"first launch can save preferences");
    const auto savedPreferences=bytes(firstRunRoot+"/preferences.json");
    Client nextRun(endpoint,firstRunRoot); require(waitForLibrary(nextRun),"registry snapshot loaded");
    require(nextRun.diagnosticLogging() && bytes(firstRunRoot+"/preferences.json")==savedPreferences &&
            nextRun.status().isEmpty(),"existing data directory and preferences survive restart");
    const QString blockedRoot=root+"/blocked-data";
    mode(blockedRoot,"keep existing file");
    for (const QString &path:QStringList{blockedRoot,blockedRoot+"/bookorbit"}) {
        Client blocked(endpoint,path); require(waitForLibrary(blocked),"registry snapshot loaded");
        blocked.restoreSession();
        require(blocked.status().contains("Не удалось создать папку данных приложения") &&
                blocked.status().contains(path) && blocked.feedback()["result"]=="error" &&
                bytes(blockedRoot)=="keep existing file",
                "failed directory creation reports its path and preserves blocking file");
    }
    registryIntentChecks(root);
    orphanCleanupRaces(root);
    registryChecks(endpoint,root);
    Client client(endpoint,root+"/client"); require(waitForLibrary(client),"registry snapshot loaded");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("client",&client);
    engine.rootContext()->setContextProperty("screenWidth",600);
    engine.rootContext()->setContextProperty("screenHeight",800);
    engine.load(QUrl("qrc:/Main.qml"));
    require(!engine.rootObjects().isEmpty(),"load actual application QML offscreen");
    QObject *window=engine.rootObjects().first();
    const auto shown=[&](const char *name) {
        const auto item=window->findChild<QObject *>(QString::fromLatin1(name));
        return item && item->property("visible").toBool();
    };
    QCoreApplication::processEvents();
    require(wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }),"login and fetch catalog");
    require(wait(client,[&] { client.download(0); }),"download initial EPUB");
    cleanupRaces(endpoint,root,bytes(client.localFile(0)));
    workerRaces(client,root,fault);
    mode(fault,"error");
    require(!wait(client,[&] { client.download(1); }),"inline download returns server error");
    require(until([&] { return shown("operationMessage") && shown("retryOperation"); }) &&
            client.feedback()["context"]=="catalog","inline download error and retry are visible in actual QML");
    mode(fault,"");
    require(wait(client,[&] { client.retry(); }),"retry inline download");
    indexed=false;
    require(!wait(client,[&] { client.open(0); }) && shown("operationMessage"),"quick-open indexing error stays visible");
    indexed=true;

    require(QMetaObject::invokeMethod(window,"connectionForm",Q_ARG(QVariant,false)),"open current connection form");
    QCoreApplication::processEvents();
    mode(fault,"audit_catalog_error");
    require(!wait(client,[&] { client.login(endpoint.toString(),"demo","demo"); }) && client.authenticated(),
            "successful authentication survives initial catalog failure");
    require(until([&] { return shown("operationMessage") && shown("retryOperation"); }) &&
            client.feedback()["context"]=="connection","catalog failure and retry remain visible on connection screen");
    mode(fault,"");
    require(wait(client,[&] { client.retry(); }),"retry catalog without entering credentials again");
    require(!window->property("settings").toBool(),"successful catalog retry completes connection navigation");
    require(until([&] { return !client.coverUrl(1).isEmpty() && !client.coverUrl(2).isEmpty(); }),"load both covers");
    coverCancellationChecks(client,window,fault);
    window->setProperty("coverGrid",true);
    auto *quickWindow=qobject_cast<QQuickWindow *>(window);
    auto findCover=[&]() -> QQuickItem * {
        std::function<QQuickItem *(QQuickItem *)> find=[&](QQuickItem *item) -> QQuickItem * {
            if (item->objectName()=="gridCover-1") return item;
            for (auto child:item->childItems()) if (auto value=find(child)) return value;
            return nullptr;
        };
        return find(quickWindow->contentItem());
    };
    require(until([&] { const auto cover=findCover(); return cover && cover->property("status").toInt()==1; }),"asynchronous cached cover reaches Ready");
    auto cover=findCover();
    require(cover->property("asynchronous").toBool() && cover->property("cache").toBool() &&
        cover->property("sourceSize").toSize()==QSize(240,320),"book cover decoding is asynchronous, cached and size-limited");
    const auto beforeCover=quickWindow->grabWindow().copy(cover->mapRectToScene(cover->boundingRect()).toAlignedRect());
    const QString firstCover=client.coverUrl(1),secondCover=client.coverUrl(2);
    mode(fault,"cover_changed");
    require(wait(client,[&] { client.refresh(); }),"refresh a changed cover");
    require(until([&] { return !client.coverUrl(1).isEmpty() && client.coverUrl(1)!=firstCover; }) &&
            client.coverUrl(2)==secondCover,"one changed cover leaves other source URLs unchanged");
    require(until([&] { const auto image=findCover(); return image && image->property("status").toInt()==1 && image->property("source").toUrl().toString()==client.coverUrl(1); }),
        "revised cover URL finishes asynchronous loading");
    cover=findCover();
    require(beforeCover!=quickWindow->grabWindow().copy(cover->mapRectToScene(cover->boundingRect()).toAlignedRect()),
        "cover cache displays new pixels after URL revision");
    auto rss=[]() -> qint64 {
        QFile status("/proc/self/status"); if (!status.open(QIODevice::ReadOnly)) return -1;
        const auto lines=status.readAll().split('\n');
        for (const auto &line:lines) if (line.startsWith("VmRSS:")) return line.simplified().split(' ')[1].toLongLong();
        return -1;
    };
    const auto memoryBefore=rss(); auto peak=memoryBefore;
    for (int i=0;i<20;++i) {
        window->setProperty("coverGrid",false); QCoreApplication::processEvents();
        window->setProperty("coverGrid",true); QCoreApplication::processEvents(); peak=qMax(peak,rss());
    }
    std::printf("MEASURE: cover_view_cycles=20 rss_before_kib=%lld rss_after_kib=%lld rss_peak_kib=%lld\n",
        static_cast<long long>(memoryBefore),static_cast<long long>(rss()),static_cast<long long>(peak));
    window->setProperty("coverGrid",false);
    mode(fault,"");
    client.showDownloaded(true);
    client.showSyncFile(101);
    position="pbr:/webkit?##epubcfi(/6/2!/4/6/1)";
    require(wait(client,[&] { client.syncFile(101); }),"establish agreed sync baseline");
    const auto bar=window->findChild<QObject *>("detailProgress"),label=window->findChild<QObject *>("detailReading");
    require(bar && label && until([&] {
        return bar->property("visible").toBool() && bar->property("value")==client.detail()["readingProgress"] &&
            label->property("text").toString().contains('%');
    }),"successful sync updates the visible QML bar and percentage without reopening details");
    position="pbr:/webkit?##epubcfi(/6/2!/4/8/1)";
    const int before=progressPuts(root);
    mode(fault,"audit_put401");
    require(!wait(client,[&] { client.syncFile(101); }) && client.authenticated() && progressPuts(root)==before+1,
            "PUT 401 renews session but never replays an old write");
    require(!wait(client,[&] { client.syncFile(101); }) && client.progressConflict() && progressPuts(root)==before+1,
            "fresh sync detects progress changed on another device during token refresh");
    require(wait(client,[&] { client.resolveProgress(true); }),"explicit fresh choice resolves conflict");
    require(until([&] { return bar->property("value")==client.detail()["readingProgress"]; }),
            "conflict resolution refreshes the existing QML progress bar");
    const int agreedPuts=progressPuts(root);
    profile="equivalent-profile";
    position="pbr:/webkit?##epubcfi(/6/2!/4/8[p3]/1:0)";
    require(wait(client,[&] { client.syncFile(101); }) && !client.progressConflict() && progressPuts(root)==agreedPuts,
            "equivalent native and server CFIs acknowledge without conflict or extra PUT");
    profile="default";
    position="pbr:/webkit?##epubcfi(/6/2!/4/8/1)";
    require(wait(client,[&] { client.syncFile(101); }),"restore baseline for original profile");

    client.showSyncFile(101);
    const QString oldFile=client.localFile(0);
    require(!oldFile.isEmpty(),"find original local file");
    const qint64 oldSize=QFileInfo(oldFile).size();
    const QString recordPath=QFileInfo(oldFile).absolutePath()+"/records/101.json";
    mode(fault,"audit_new_file");
    require(!wait(client,[&] { client.verifyLibrary(); }) && client.detail()["remoteFileChanged"].toBool(),
            "verification marks replacement with a different byte count");
    require(wait(client,[&] { client.downloadSelected(); }),"repair from cached card refreshes file metadata");
    const QString replacement=client.localFile(0);
    require(replacement!=oldFile && QFileInfo(replacement).size()>oldSize && !QFile::exists(oldFile),
            "valid larger EPUB replaces old version only after validation");
    const QByteArray replacementBytes=bytes(replacement);
    mode(fault,"audit_zip_file");
    require(!wait(client,[&] { client.verifyLibrary(); }),"mark non-EPUB server replacement");
    const QByteArray recordBefore=bytes(recordPath);
    require(!wait(client,[&] { client.downloadSelected(); }) && client.localFile(0)==replacement &&
            bytes(replacement)==replacementBytes && bytes(recordPath)==recordBefore,
            "ordinary ZIP cannot replace a valid EPUB or its persisted record");
    storageFailureChecks(endpoint,root,fault);
    staleFirstDownloadChecks(endpoint,root,fault);
    downloadJobChecks(endpoint,root,fault);
    tabNavigationChecks(endpoint,root,fault);
    syncCollectionNavigationChecks(endpoint,root,fault);
    commitBoundaryChecks(endpoint,root,fault);
    modelChecks();
    presentationChecks(app,russian,endpoint,root);
    controlRegressions(endpoint,root,fault);
    downloadRecordChecks(endpoint,root,fault);
    syncIntentChecks(endpoint,root,fault);
    syncAvailabilityChecks(endpoint,root,fault);
    syncRequestChecks(endpoint,root,fault);
    progressTransportChecks(endpoint,root,fault);
    std::puts("PASS: audit regressions");
    return 0;
}

#include "audit_check.moc"
