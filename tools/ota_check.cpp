#include "ota.h"
#include "zip.h"
#include "client.h"
#include "update.h"
#include "check_wait.h"
#include "worker_gate.h"
#include "file_work.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QQuickItem>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QSemaphore>
#include <QTcpServer>
#include <QTcpSocket>
#include <QHostAddress>
#include <QJsonArray>
#include <QUuid>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstdarg>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <sys/stat.h>

struct UpdateManagerCheck {
    static void ui(UpdateManager &updater, const QString &phase) {
        updater.phase=phase; updater.candidateVersion="9.9.9";
        updater.releaseNotes=QString("Release notes line\n").repeated(100);
        emit updater.changed();
    }
    static void ready(UpdateManager &updater, const QJsonObject &manifest) {
        updater.prepared=manifest; updater.phase="ready";
    }
    static void verify(UpdateManager &updater,const QString &directory, const QString &version=Ota::version()) {
        ++updater.generation; updater.attemptDir=directory; updater.candidateVersion=version; updater.verifyArchive();
    }
    static FileCancellation task(const UpdateManager &updater) { return updater.fileTask; }
    static QNetworkReply *reply(const UpdateManager &updater) { return updater.active.data(); }
    static bool installRecovered(UpdateManager &updater) {
        if (!updater.client->prepareUpdate()) return false;
        updater.installPrepared(updater.phase=="unconfirmed");
        return true;
    }
    static void install(UpdateManager &updater,const QString &directory,const QJsonObject &manifest,bool confirm=false) {
        updater.attemptDir=directory; updater.prepared=manifest;
        if(!confirm && !QFile::exists(directory+"/release.json")) {
            QFile metadata(directory+"/release.json"); metadata.open(QIODevice::WriteOnly); metadata.write("test metadata");
        }
        updater.client->prepareUpdate();
        updater.installPrepared(confirm);
    }
    static void source(UpdateManager &updater,const QUrl &url) {
        updater.apiBase=url; updater.cache=updater.normalizeCache(updater.cache); updater.startupDone=true;
    }
    static void loseCache(UpdateManager &updater) { updater.cache={}; }
    static bool automaticStarted(const UpdateManager &updater) { return updater.automaticAttempted || updater.cache.contains("lastAutomatic"); }
    static void timeout(UpdateManager &updater) { QMetaObject::invokeMethod(&updater.totalDeadline,"timeout",Qt::DirectConnection); }
};

#ifdef BOOKORBIT_FSYNC_CHECK
enum class SyncFailure { None, File, Directory, DirectoryOpen, ReplaceName, NoSpace };
struct InstallGate {
    QSemaphore entered, resume;
};
struct Fault {
    SyncFailure sync=SyncFailure::None;
    QString target{}, unlinkPath{}, rmdirPath{};
    std::shared_ptr<InstallGate> installGate{};
};
static std::mutex faultMutex;
static Fault activeFault;
static void setFault(Fault fault={}) {
    std::lock_guard lock(faultMutex);
    activeFault=std::move(fault);
}
static Fault faultSnapshot() {
    std::lock_guard lock(faultMutex);
    return activeFault;
}
struct SyncTrace {
    QString target, staged;
    QStringList calls;
    QByteArray targetAtDirectorySync;
    bool stagedAtDirectorySync=false;
};
static thread_local SyncTrace *syncTrace=nullptr;
static bool rejectDirectory(const char *path, int flags) {
    if (!(flags & O_DIRECTORY) || !(flags & O_NOFOLLOW)) return false;
    const auto fault = faultSnapshot();
    return fault.sync == SyncFailure::DirectoryOpen && QFile::decodeName(path) == QFileInfo(fault.target).absolutePath();
}
extern "C" int __real_open(const char *, int, ...);
extern "C" int __real_open64(const char *, int, ...);
extern "C" int __wrap_open(const char *path, int flags, ...) {
    if (rejectDirectory(path, flags)) { errno = EACCES; return -1; }
    va_list args;
    va_start(args, flags);
    const auto mode = (flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE ? va_arg(args, mode_t) : 0;
    va_end(args);
    return __real_open(path, flags, mode);
}
extern "C" int __wrap_open64(const char *path, int flags, ...) {
    if (rejectDirectory(path, flags)) { errno = EACCES; return -1; }
    va_list args;
    va_start(args, flags);
    const auto mode = (flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE ? va_arg(args, mode_t) : 0;
    va_end(args);
    return __real_open64(path, flags, mode);
}
extern "C" int __real_unlink(const char *path);
extern "C" int __wrap_unlink(const char *path) {
    const auto failurePath=faultSnapshot().unlinkPath;
    if(!failurePath.isEmpty() && QFile::decodeName(path)==failurePath) { errno=EACCES; return -1; }
    return __real_unlink(path);
}
extern "C" int __real_rmdir(const char *path);
extern "C" int __wrap_rmdir(const char *path) {
    const auto failurePath=faultSnapshot().rmdirPath;
    if(!failurePath.isEmpty() && QFile::decodeName(path)==failurePath) { errno=EACCES; return -1; }
    return __real_rmdir(path);
}
extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd) {
    const auto fault=faultSnapshot();
    if (!syncTrace && fault.sync==SyncFailure::None && !fault.installGate) return __real_fsync(fd);
    struct stat info{};
    if(::fstat(fd,&info)!=0) return -1;
    const bool directory=S_ISDIR(info.st_mode);
    if (syncTrace) {
        syncTrace->calls << (directory ? "directory" : "file");
        if (directory) {
            syncTrace->targetAtDirectorySync=Ota::read(syncTrace->target,100);
            syncTrace->stagedAtDirectorySync=QFile::exists(syncTrace->staged);
        }
    }
    struct stat destinationDir{};
    const bool destinationSync=fault.target.isEmpty() || (::stat(QFile::encodeName(QFileInfo(fault.target).absolutePath()),&destinationDir)==0 &&
        destinationDir.st_dev==info.st_dev && destinationDir.st_ino==info.st_ino);
    const bool destinationFile=fault.target.isEmpty() || QFileInfo(QFileInfo("/proc/self/fd/"+QString::number(fd)).symLinkTarget()).absolutePath()==QFileInfo(fault.target).absolutePath();
    if (!directory && destinationFile && fault.installGate) {
        // The signed intent is durable, but QSaveFile has not replaced the old executable yet.
        fault.installGate->entered.release();
        if (!fault.installGate->resume.tryAcquire(1,10000)) { errno=ETIMEDOUT; return -1; }
    }
    if (!directory && destinationFile && fault.sync==SyncFailure::NoSpace) { errno=ENOSPC; return -1; }
    if((directory && destinationSync && fault.sync==SyncFailure::Directory) || (!directory && destinationFile && fault.sync==SyncFailure::File)) {
        errno=EIO; return -1;
    }
    if (directory && destinationSync && fault.sync == SyncFailure::ReplaceName) {
        if (__real_fsync(fd) != 0) return -1;
        return ::rename(QFile::encodeName(fault.target + ".swap"), QFile::encodeName(fault.target));
    }
    return __real_fsync(fd);
}
#endif

static void check(bool ok,const char *label) { std::printf("%s: %s\n",ok?"PASS":"FAIL",label); if(!ok) std::exit(1); }
static void put16(QByteArray &b,quint16 v) { b.append(char(v)); b.append(char(v>>8)); }
static void put32(QByteArray &b,quint32 v) { put16(b,v); put16(b,v>>16); }
static QByteArray archive(const QByteArray &name,const QByteArray &data,const QByteArray &deflated={}) {
    const auto &packed=deflated.isEmpty() ? data : deflated;
    const quint16 method=deflated.isEmpty() ? 0 : 8;
    QByteArray b; const auto crc=crc32(0,reinterpret_cast<const Bytef*>(data.constData()),data.size());
    put32(b,0x04034b50); put16(b,20); put16(b,0); put16(b,method); put32(b,0); put32(b,crc); put32(b,packed.size()); put32(b,data.size()); put16(b,name.size()); put16(b,0); b+=name; b+=packed;
    const auto offset=b.size();
    put32(b,0x02014b50); put16(b,20); put16(b,20); put16(b,0); put16(b,method); put32(b,0); put32(b,crc); put32(b,packed.size()); put32(b,data.size()); put16(b,name.size()); put16(b,0); put16(b,0); put16(b,0); put16(b,0); put32(b,0); put32(b,0); b+=name;
    const auto central=b.size()-offset;
    put32(b,0x06054b50); put16(b,0); put16(b,0); put16(b,1); put16(b,1); put32(b,central); put32(b,offset); put16(b,0); return b;
}
static QByteArray deflateData(const QByteArray &data,int flush=Z_FINISH) {
    z_stream z{};
    check(deflateInit2(&z,6,Z_DEFLATED,-MAX_WBITS,8,Z_DEFAULT_STRATEGY)==Z_OK,"initialize fixture compressor");
    QByteArray packed(deflateBound(&z,data.size())+16,0);
    z.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(data.constData())); z.avail_in=data.size();
    z.next_out=reinterpret_cast<Bytef*>(packed.data()); z.avail_out=packed.size();
    const int rc=deflate(&z,flush);
    check(rc==(flush==Z_FINISH ? Z_STREAM_END : Z_OK) && !z.avail_in && z.avail_out,"compress fixture");
    packed.resize(z.total_out); deflateEnd(&z); return packed;
}
static void closeDuringRequest(FileExecutor &executor,Client &client,const QString &root) {
    QTcpServer stalled;
    check(stalled.listen(QHostAddress::LocalHost,0),"listen for an unfinished update request");
    bool aborted=false,notified=false;
    {
        int startups=0;
        UpdateManager manager(executor,&client,root+"/request-shutdown",root+"/bookorbit.app");
        check(waitUntil([&] { return manager.state()=="idle"; }),"shutdown request starts after recovery");
        manager.setAutomatic(false);
        QObject::connect(&manager,&UpdateManager::startupCommitted,&client,[&] {
            ++startups;
            client.startupRestoreSession();
        });
        manager.windowReady();
        manager.windowReady();
        check(startups==1,"window readiness starts session restoration only once");
        UpdateManagerCheck::source(manager,QUrl("http://127.0.0.1:"+QString::number(stalled.serverPort())));
        manager.check();
        check(waitUntil([&] { return stalled.hasPendingConnections(); }) && manager.state()=="checking",
              "interrupt an active HTTP request before its response");
        auto *reply=UpdateManagerCheck::reply(manager);
        check(reply && reply->isRunning(),"update reply is still active");
        QObject::connect(reply,&QNetworkReply::finished,&client,[reply,&aborted] {
            aborted=reply->error()==QNetworkReply::OperationCanceledError;
        });
        QObject::connect(&manager,&UpdateManager::changed,&client,[&] { notified=true; });
    }
    check(aborted && !notified,"shutdown aborts the reply without publishing an update failure");
}

static void closeOnDiagnosticFailure(const QString &base) {
    FileExecutor executor;
    Client client(executor, QUrl("https://example.test"), base, nullptr, false);
    check(waitForLibrary(client) && client.setDiagnosticLogging(true), "enable update diagnostics before startup");
    auto manager = std::make_unique<UpdateManager>(executor, &client, base, base + "/bookorbit.app");
    check(waitUntil([&] { return manager->state() == "idle"; }), "wait for initial recovery before blocking the log");
    const auto path = client.diagnosticLogPath();
    check(QFile::remove(path) && QDir().mkdir(path), "block the log during window readiness");
    int startups = 0;
    QObject::connect(manager.get(), &UpdateManager::startupCommitted, &client, [&] { ++startups; });
    QObject::connect(&client, &Client::settingsChanged, manager.get(), [&] {
        if (!client.diagnosticError().isEmpty()) manager.reset();
    });
    manager->windowReady();
    check(startups == 1 && manager && !client.diagnosticError().isEmpty() && waitUntil([&] { return !manager; }),
          "a log error can close the manager only after the startup transition finishes");
    check(QDir().rmdir(path), "restore access to the log");
    client.logDiagnostic("storage.recovered");
    check(client.diagnosticError().isEmpty() && Ota::read(path, 4096).contains("storage.recovered"),
          "logging recovers after the update manager is gone");
}
static void cacheRegressions(FileExecutor &executor,Client &client,const QString &root) {
    QTcpServer server; check(server.listen(QHostAddress::LocalHost,0),"local update fixture listens");
    const auto endpoint=QUrl("http://127.0.0.1:"+QString::number(server.serverPort()));
    QJsonArray assets;
    for(const auto *name:{"bookorbit-pb634.zip","SHA256SUMS"}) assets.append(QJsonObject{
        {"name",name},{"size",100},{"browser_download_url","https://github.com/consolko/pb-bo-client/releases/download/v2.0.0/"+QString(name)}});
    QJsonObject release{{"tag_name","v2.0.0"},{"draft",false},{"prerelease",false},{"assets",assets},
                        {"body",QString(20000,'n')},{"ignored",QString(900000,'x')}};
    QByteArray response=QJsonDocument(release).toJson(QJsonDocument::Compact);
    int status=200; QList<QByteArray> requests;
    QObject::connect(&server,&QTcpServer::newConnection,&server,[&] {
        while(server.hasPendingConnections()) {
            auto *socket=server.nextPendingConnection(); auto request=std::make_shared<QByteArray>();
            QObject::connect(socket,&QTcpSocket::readyRead,socket,[&,socket,request] {
                request->append(socket->readAll());
                if(socket->property("served").toBool() || !request->contains("\r\n\r\n")) return;
                socket->setProperty("served",true); requests.append(*request);
                const auto body=status==304 ? QByteArray{} : response;
                socket->write("HTTP/1.1 "+QByteArray::number(status)+" OK\r\nETag: \"release-v1\"\r\nContent-Length: "+QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);
                socket->disconnectFromHost();
            });
            QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
        }
    });
    {
        WorkerGate gate(executor,&client);
        check(waitUntil([&] { return gate.entered->load(); }),"hold startup recovery past the automatic-check timer");
        UpdateManager delayed(executor,&client,root+"/delayed-auto",root+"/bookorbit.app");
        UpdateManagerCheck::source(delayed,endpoint);
        const int before=requests.size();
        delayed.automaticCheck();
        check(delayed.state()=="recovering" && !UpdateManagerCheck::automaticStarted(delayed) && requests.size()==before,
              "pending recovery does not consume the automatic attempt or its 24-hour interval");
        gate.open();
        check(waitUntil([&] { return delayed.state()=="available"; }) && requests.size()==before+1 && UpdateManagerCheck::automaticStarted(delayed),
              "automatic HTTP check runs after delayed startup recovery");
    }
    QString error; const auto data=root+"/cache-regression";
    {
        UpdateManager updater(executor,&client,data,root+"/bookorbit.app");
        check(waitUntil([&] { return updater.state()!="recovering"; }),"cache test recovery settles");
        updater.setAutomatic(false); UpdateManagerCheck::source(updater,endpoint);
        updater.check(); check(waitUntil([&] { return updater.state()!="checking"; }) && updater.state()=="available","large release response passes through real HTTP handling");
        const auto preferences=Ota::read(data+"/update/preferences.json",65536),cached=Ota::read(data+"/update/release-cache.json",128*1024);
        check(preferences.size()<100 && QJsonDocument::fromJson(preferences).object()["automatic"]==false && !cached.isEmpty() && !cached.contains("ignored"),"network cache stores only release fields separately from settings");
        check(updater.notes().size()==12000,"release notes are bounded before caching");
        status=304; updater.check();
        check(waitUntil([&] { return updater.state()!="checking"; }) && updater.state()=="available" && requests.last().toLower().contains("if-none-match: \"release-v1\""),"304 reuses the matching validated release and ETag");
        UpdateManagerCheck::loseCache(updater); const int before=requests.size(); updater.check();
        check(waitUntil([&] { return updater.state()!="checking"; }) && updater.state()=="error" && requests.size()==before+2 && !requests.last().toLower().contains("if-none-match"),"304 without cache retries unconditionally once and stops");
        status=200; response="{"; updater.check();
        check(waitUntil([&] { return updater.state()!="checking"; }) && updater.state()=="error" && !updater.automatic(),"malformed response never changes automatic preference");
        response=QByteArray(1024*1024+1,'x'); updater.check();
        check(waitUntil([&] { return updater.state()!="checking"; }) && updater.state()=="error" && !updater.automatic(),"oversized response never changes automatic preference");
        auto duplicate=release; auto extra=assets; extra.append(assets.last()); duplicate["assets"]=extra;
        response=QJsonDocument(duplicate).toJson(QJsonDocument::Compact); updater.check();
        check(waitUntil([&] { return updater.state()!="checking"; }) && updater.state()=="error","duplicate checksum asset is rejected before caching");
    }
    for(const auto &damage:{QByteArray("{"),QByteArray(128*1024+1,'x')}) {
        check(Ota::save(data+"/update/release-cache.json",damage,&error),"damage only the network cache");
        UpdateManager restarted(executor,&client,data,root+"/bookorbit.app");
        check(!restarted.automatic() && waitUntil([&] { return restarted.state()!="recovering"; }),"automatic=false survives restart with invalid cache");
        UpdateManagerCheck::source(restarted,endpoint); status=200; response=QJsonDocument(release).toJson(QJsonDocument::Compact);
        restarted.check();
        check(waitUntil([&] { return restarted.state()!="checking"; }) && restarted.state()=="available" && !requests.last().toLower().contains("if-none-match"),"invalid cache causes an unconditional HTTP check");
    }
    check(QFile::remove(data+"/update/release-cache.json") && QDir().mkdir(data+"/update/release-cache.json"),"simulate cache persistence failure");
    {
        UpdateManager restarted(executor,&client,data,root+"/bookorbit.app");
        check(waitUntil([&] { return restarted.state()!="recovering"; }),"unwritable cache recovery settles");
        UpdateManagerCheck::source(restarted,endpoint); restarted.check();
        check(waitUntil([&] { return restarted.state()!="checking"; }) && restarted.state()=="available" && !restarted.automatic(),"cache write failure does not fail the valid release or reset settings");
    }
    const auto legacy=root+"/legacy-update";
    check(QDir().mkpath(legacy+"/update") && Ota::saveJson(legacy+"/update/preferences.json",{{"automatic",false},{"source","https://api.github.com"},{"release",release},{"etag","\"legacy\""}},&error),"large legacy preferences fixture");
    {
        UpdateManager migrated(executor,&client,legacy,root+"/bookorbit.app");
        check(!migrated.automatic() && QFileInfo(legacy+"/update/preferences.json").size()<100 && !Ota::read(legacy+"/update/release-cache.json",128*1024).isEmpty(),"legacy preferences larger than 64 KiB migrate without losing automatic=false");
    }
    UpdateManager migratedAgain(executor,&client,legacy,root+"/bookorbit.app");
    check(!migratedAgain.automatic(),"migrated preference survives another restart");
}

static auto signedAttempt(const QString &base,const QString &package,const QString &target,bool intent=false) {
    QString error;
    const auto directory=base+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    check(QDir().mkpath(directory),"create signed recovery matrix attempt");
    Zip archive(package); const auto bytes=archive.read("release.json",65536);
    QJsonObject manifest;
    check(Ota::verifyManifest(bytes,archive.read("release.sig",64),&manifest,&error) &&
        Ota::stageArchive(package,directory+"/bookorbit.next",manifest["version"].toString(),&manifest,&error) &&
        Ota::save(directory+"/release.json",bytes,&error) && Ota::save(directory+"/release.sig",archive.read("release.sig",64),&error),
        "persist independently signed recovery matrix package");
    if (intent) check(Ota::saveJson(directory+"/install.json",{{"destination",target}},&error),"persist legacy installation intent");
    return std::make_pair(directory,manifest);
}

static void closeDuringVerification(const QString &base,const QString &current,const QString &next,bool closeClient) {
    const auto target=base+"/bookorbit.app";
    const auto pending=base+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto abandoned=base+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString error;
    std::unique_ptr<WorkerGate> gate;
    {
        FileExecutor executor;
        Client client(executor,QUrl("https://example.test"),base,nullptr,false);
        check(waitForLibrary(client) && Ota::save(target,"old version",&error),"shutdown verification fixture");
        auto manager=std::make_unique<UpdateManager>(executor,&client,base,target);
        check(waitUntil([&] { return manager->state()=="idle"; }),"verification fixture recovery complete");
        gate=std::make_unique<WorkerGate>(executor,&client);
        check(waitUntil([&] { return gate->entered->load(); }),"hold the shared worker before verification");
        check(QDir().mkpath(pending) && QFile::copy(current,pending+"/archive.zip") &&
              QDir().mkpath(abandoned) && Ota::save(abandoned+"/archive.zip","stale",&error),
              "queue a signed archive beside an abandoned download");
        signedAttempt(base,next,target);
        UpdateManagerCheck::verify(*manager,pending);
        const auto token=UpdateManagerCheck::task(*manager);
        check(manager->state()=="verifying" && token && !fileCancelled(token),"verification waits on the client worker");
        manager.reset();
        check(fileCancelled(token) && !client.busy(),"destroying the manager cancels pending verification");
        if (!closeClient) {
            bool drained=false;
            executor.submit(&client,[](const FileCancellation &) { return true; },[&](bool,bool) { drained=true; });
            gate->open();
            check(waitUntil([&] { return drained; }),"cancelled verification drains without the manager");
        }
        // Otherwise the executor must stop the occupied worker without another GUI event.
    }
    check(!QFile::exists(pending+"/bookorbit.next") && QFile::exists(abandoned+"/archive.zip"),
          "manager destruction never starts a scan or publishes a cancelled package");
    FileExecutor executor;
    Client client(executor,QUrl("https://example.test"),base,nullptr,false);
    UpdateManager restarted(executor,&client,base,target);
    check(waitUntil([&] { return restarted.state()!="recovering"; }) && restarted.state()=="ready" &&
          !QFile::exists(abandoned) && !QFile::exists(pending) && Ota::read(target,100)=="old version",
          "only startup removes abandoned downloads and restores the verified newer version");
}

static void stopAfterVerification(const QString &base, const QString &package, bool cancel) {
    const auto target = base + "/bookorbit.app";
    const auto directory = base + "/update/attempt-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto metadata = QJsonDocument::fromJson(Zip(package).read("release.json", 65536)).object();
    FileExecutor executor;
    Client client(executor, QUrl("https://example.test"), base, nullptr, false);
    {
        UpdateManager manager(executor, &client, base, target);
        check(waitUntil([&] { return manager.state() == "idle"; }) &&
              QDir().mkpath(directory) && QFile::copy(package, directory + "/archive.zip"),
              "start verifying a newer signed update");
        UpdateManagerCheck::verify(manager, directory, metadata["version"].toString());
        // Wait for the worker without delivering the result to the manager.
        const auto verified = std::make_shared<QSemaphore>();
        executor.submit(&client, [verified](const FileCancellation &) {
            verified->release();
            return true;
        }, [](bool, bool) {});
        check(verified->tryAcquire(1, 5000) && manager.state() == "verifying" &&
              QFile::exists(directory + "/release.sig"), "signed package is durable before GUI delivery");
        if (cancel) manager.cancel();
    }
    UpdateManager restarted(executor, &client, base, target);
    check(waitUntil([&] { return restarted.state() != "recovering"; }) &&
          (cancel ? restarted.state() == "idle" && !QFile::exists(directory)
                  : restarted.state() == "ready" && QFile::exists(directory + "/bookorbit.next")),
          cancel ? "explicit cancellation discards a completed verification before delivery"
                 : "manager shutdown preserves a completed verification before delivery");
}

static void exitBeforeInstall(const QString &base, const QString &package) {
    const auto target = base + "/bookorbit.app";
    const auto [directory, manifest] = signedAttempt(base, package, target);
    std::unique_ptr<WorkerGate> gate;
    {
        FileExecutor executor;
        Client client(executor, QUrl("https://example.test"), base, nullptr, false);
        UpdateManager manager(executor, &client, base, target);
        check(waitForLibrary(client) && waitUntil([&] { return manager.state() == "ready"; }),
              "prepare a queued installation");
        gate = std::make_unique<WorkerGate>(executor, &client);
        check(waitUntil([&] { return gate->entered->load(); }) &&
              UpdateManagerCheck::installRecovered(manager) && client.busy(),
              "installation is queued behind a running file task");
    }
    check(!QFile::exists(target) && !QFile::exists(directory + "/install.json") &&
          Ota::hashFile(directory + "/bookorbit.next") == manifest["sha256"].toString(),
          "application exit leaves an unstarted installation prepared");
}

#ifdef BOOKORBIT_FSYNC_CHECK
enum class InstallShutdown { Manager, Application, OnUnlock };

static void closeDuringInstall(const QString &base,const QString &next,InstallShutdown when,bool cleanupPending) {
    const auto target=base+"/applications/bookorbit.app";
    QString error;
    check(QDir().mkpath(base+"/applications") && Ota::save(target,"old version",&error),"shutdown install fixture");
    const auto [directory,manifest]=signedAttempt(base,next,target);
    const auto gate=std::make_shared<InstallGate>();
    {
        FileExecutor executor;
        Client client(executor,QUrl("https://example.test"),base,nullptr,false);
        auto manager=std::make_unique<UpdateManager>(executor,&client,base,target);
        check(waitForLibrary(client) && waitUntil([&] { return manager->state()=="ready"; }),
              "restore the signed update before interrupting installation");
        setFault({.sync=cleanupPending ? SyncFailure::None : SyncFailure::Directory,.target=target,
                  .unlinkPath=cleanupPending ? directory+"/release.sig" : QString{},.installGate=gate});
        check(UpdateManagerCheck::installRecovered(*manager) && gate->entered.tryAcquire(1,5000) &&
              manager->state()=="installing" && client.busy() && Ota::read(target,100)=="old version",
              "pause installation between durable intent and atomic replacement");
        check(!client.setDiagnosticLogging(true) && !client.diagnosticLogging() && client.busy() &&
              !client.prepareUpdate(), "changing settings cannot release an installation lock");
        if (when==InstallShutdown::OnUnlock) {
            QObject::connect(&client,&Client::operationChanged,manager.get(),[&] {
                if (!client.busy()) manager.reset();
            });
        } else {
            manager.reset();
            check(client.busy() && !client.prepareUpdate(),"destroying the manager keeps the active installation locked");
        }
        if (when==InstallShutdown::Application) {
            // No GUI callbacks can be required to complete the replacement or join the worker.
            QObject::connect(&client,&QObject::destroyed,[gate] { gate->resume.release(); });
        } else {
            gate->resume.release();
            check(waitUntil([&] { return !client.busy(); }) && !manager && client.prepareUpdate(),
                  when==InstallShutdown::OnUnlock ? "the unlock signal may synchronously destroy the update manager" :
                  "the surviving client accepts work when installation finishes without the manager");
            client.cancelUpdate();
        }
    }
    setFault();
    const auto installed=fileStamp(target);
    const auto receipt=QJsonDocument::fromJson(Ota::read(directory+"/install.json",128*1024)).object();
    check(installed.valid && Ota::hashFile(target)==manifest["sha256"].toString() &&
          receipt["destination"]==target && !receipt["manifest"].toString().isEmpty() && !receipt["signature"].toString().isEmpty() &&
          QFile::exists(directory+"/bookorbit.next")==(!cleanupPending) && QFile::exists(directory+"/release.json")==(!cleanupPending),
          "shutdown preserves the signed receipt and the actual replacement outcome");
    if (!cleanupPending && when == InstallShutdown::Manager) {
        for (auto failure : {SyncFailure::DirectoryOpen, SyncFailure::Directory}) {
            setFault({.sync = failure, .target = target});
            const auto outcome = Ota::finishInstall(directory + "/bookorbit.next", target, manifest);
            setFault();
            const auto operation = failure == SyncFailure::DirectoryOpen ? "install.open_directory:" : "install.sync_directory:";
            check(outcome.state == Ota::InstallState::ReplacedUnconfirmed && outcome.detail.startsWith(operation) &&
                  fileStamp(target) == installed && Ota::hashFile(directory + "/bookorbit.next") == manifest["sha256"].toString() &&
                  QJsonDocument::fromJson(Ota::read(directory + "/install.json", 128*1024)).object() == receipt,
                  "directory open and sync failures keep the signed receipt and staged update for a restart");
        }
    }
    FileExecutor executor;
    Client client(executor,QUrl("https://example.test"),base,nullptr,false);
    UpdateManager restarted(executor,&client,base,target);
    check(waitForLibrary(client) && waitUntil([&] { return restarted.state()!="recovering"; }) &&
          restarted.state()=="unconfirmed" && restarted.availableVersion()==manifest["version"].toString(),
          "restart recovers the replaced executable even after partial metadata cleanup");
    check(UpdateManagerCheck::installRecovered(restarted) && waitUntil([&] { return restarted.state()=="installed"; }) &&
          !client.busy() && !QFile::exists(directory) && fileStamp(target)==installed,
          "confirmation removes the attempt without replacing the executable a second time");
}
#endif

static void lostCandidate(const QString &base,const QString &package,bool restart) {
    FileExecutor executor;
    Client client(executor,QUrl("https://example.test"),base,nullptr,false);
    const auto target=base+"/bookorbit.app";
    QString error;
    check(waitForLibrary(client) && Ota::save(target,"old version",&error),"O01 isolated target");
    const auto [directory,manifest]=signedAttempt(base,package,target);
    const auto file=directory+"/bookorbit.next";
    auto manager=std::make_unique<UpdateManager>(executor,&client,base,target);
    check(waitUntil([&]{ return manager->state()=="ready"; }),"O01 signed package recovered");
    if (!restart) {
        auto bytes=Ota::read(file,Ota::maxClient);
        bytes.back()^=1;
        check(Ota::save(file,bytes,&error),"O01 replace staged bytes without changing the length");
    } else check(QFile::remove(file),"O01 remove candidate between verification and install");
    check(UpdateManagerCheck::installRecovered(*manager) &&
          waitUntil([&]{ return manager->state()!="installing"; }) && manager->state()=="error" &&
          !client.busy() && manager->availableVersion().isEmpty() && !QFile::exists(directory+"/install.json") &&
          Ota::read(target,100)=="old version","O01 missing or damaged file releases ready and keeps the installed app");
    if (restart) {
        manager.reset();
        manager=std::make_unique<UpdateManager>(executor,&client,base,target);
        check(waitUntil([&]{ return manager->state()=="idle"; }),"O01 invalid candidate cannot become ready on restart");
    }

    QTcpServer server;
    check(server.listen(QHostAddress::LocalHost,0),"O01 local release server");
    const QString endpoint="http://127.0.0.1:"+QString::number(server.serverPort());
    const auto zip=Ota::read(package,Ota::maxArchive);
    const auto checksums=Ota::hashFile(package).toLatin1()+"  bookorbit-pb634.zip\n";
    QJsonArray assets;
    for (const auto &name:QStringList{"bookorbit-pb634.zip","SHA256SUMS"})
        assets.append(QJsonObject{{"name",name},{"size",name=="SHA256SUMS" ? checksums.size() : zip.size()},
                                  {"browser_download_url",endpoint+"/"+name}});
    const auto release=QJsonDocument(QJsonObject{{"tag_name",manifest["tag"]},{"draft",false},
        {"prerelease",false},{"assets",assets}}).toJson();
    int downloads=0;
    QObject::connect(&server,&QTcpServer::newConnection,&server,[&] {
        auto *socket=server.nextPendingConnection();
        QObject::connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
            if (!socket->canReadLine() || socket->property("sent").toBool()) return;
            socket->setProperty("sent",true);
            const auto path=socket->readLine().split(' ').value(1);
            const bool archive=path=="/bookorbit-pb634.zip";
            if (archive) ++downloads;
            const auto &body=archive ? zip : path=="/SHA256SUMS" ? checksums : release;
            socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: "+QByteArray::number(body.size())+"\r\n\r\n"+body);
            socket->disconnectFromHost();
        });
    });
    UpdateManagerCheck::source(*manager,QUrl(endpoint));
    manager->check();
    check(waitUntil([&]{ return manager->state()=="available"; }),"O01 check for updates works again");
    manager->download();
    check(waitUntil([&]{ return manager->state()=="ready"; }) && downloads==1 &&
          Ota::read(target,100)=="old version","O01 a fresh signed package can be downloaded and verified");
#ifdef BOOKORBIT_FSYNC_CHECK
    setFault({.sync=SyncFailure::NoSpace,.target=target});
    check(UpdateManagerCheck::installRecovered(*manager) && waitUntil([&]{ return manager->state()=="ready"; }) &&
          Ota::read(target,100)=="old version","O01 ENOSPC before replacement retains the valid retry");
    setFault();
    check(UpdateManagerCheck::installRecovered(*manager) && waitUntil([&]{ return manager->state()=="installed"; }) &&
          Ota::hashFile(target)==manifest["sha256"].toString() && downloads==1,"O01 retry uses the verified copy");
#endif
}

static void recoveryMatrix(const QString &root,const QString &current,const QString &next,const QString &old,const QString &newest) {
    lostCandidate(root+"/lost-candidate",next,false);
    lostCandidate(root+"/changed-candidate",next,true);
    QString error;
    stopAfterVerification(root+"/close-after-verification",next,false);
    stopAfterVerification(root+"/cancel-after-verification",next,true);
    exitBeforeInstall(root+"/exit-before-install",next);
    for (bool closeClient:{false,true}) {
        const auto base=root+(closeClient ? "/shutdown-application" : "/shutdown-manager");
        closeDuringVerification(base+"-verify",current,next,closeClient);
#ifdef BOOKORBIT_FSYNC_CHECK
        const auto when=closeClient ? InstallShutdown::Application : InstallShutdown::Manager;
        closeDuringInstall(base+"-sync",next,when,false);
        closeDuringInstall(base+"-cleanup",next,when,true);
#endif
    }
#ifdef BOOKORBIT_FSYNC_CHECK
    closeDuringInstall(root+"/shutdown-on-unlock",next,InstallShutdown::OnUnlock,false);
#endif
    {
        const auto base=root+"/matrix-versions",target=base+"/bookorbit.app";
        FileExecutor executor;
        Client subject(executor,QUrl("https://example.test"),base,nullptr,false); check(waitForLibrary(subject),"registry snapshot loaded");
        check(Ota::save(target,Zip(current).read("bookorbit.app",Ota::maxClient),&error),"installed current executable fixture");
        const auto proof=signedAttempt(base,current,target),stale=signedAttempt(base,old,target),lower=signedAttempt(base,next,target),higher=signedAttempt(base,newest,target);
        const auto incomplete=base+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
        check(QDir().mkpath(incomplete) && Ota::save(incomplete+"/bookorbit.next","unverified executable",&error),"interruption after staging but before signed metadata");
        UpdateManager manager(executor,&subject,base,target);
        check(waitUntil([&] { return manager.state()!="recovering"; }) && manager.state()=="ready" &&
            manager.availableVersion()==higher.second["version"].toString(),"highest verified version wins independently of directory names");
        check(!QFile::exists(stale.first) && !QFile::exists(incomplete) && !QFile::exists(lower.first) && !QFile::exists(proof.first) && QFile::exists(higher.first+"/bookorbit.next"),
            "startup removes obsolete, incomplete and duplicate ready packages after confirming the installed application");
    }
    {
        const auto base=root+"/matrix-usb",target=base+"/bookorbit.app";
        FileExecutor executor;
        Client subject(executor,QUrl("https://example.test"),base,nullptr,false); check(waitForLibrary(subject),"registry snapshot loaded");
        check(Ota::save(target,Zip(newest).read("bookorbit.app",Ota::maxClient),&error),"USB installed a newer signed executable");
        const auto proof=signedAttempt(base,newest,target),obsolete=signedAttempt(base,next,target,true);
        UpdateManager manager(executor,&subject,base,target);
        check(waitUntil([&] { return manager.state()!="recovering"; }) && manager.state()=="idle" && !QFile::exists(obsolete.first) && !QFile::exists(proof.first),
            "a newer confirmed USB installation retires older signed attempts and installation intents");
    }
    {
        const auto base=root+"/matrix-priority",target=base+"/bookorbit.app";
        FileExecutor executor;
        Client subject(executor,QUrl("https://example.test"),base,nullptr,false); check(waitForLibrary(subject),"registry snapshot loaded");
        check(Ota::save(target,Zip(current).read("bookorbit.app",Ota::maxClient),&error),"unconfirmed current installation fixture");
        const auto future=signedAttempt(base,newest,target),installed=signedAttempt(base,current,target,true);
        UpdateManager manager(executor,&subject,base,target);
        check(waitUntil([&] { return manager.state()!="recovering"; }) && manager.state()=="unconfirmed" &&
            manager.availableVersion()==installed.second["version"].toString() && QFile::exists(future.first+"/bookorbit.next"),
            "confirmation takes priority over a newer ready package and retains both recovery copies");
    }
    for (bool byteLimit:{false,true}) {
        const auto base=root+(byteLimit ? "/matrix-bytes" : "/matrix-count"),target=base+"/bookorbit.app";
        FileExecutor executor;
        Client subject(executor,QUrl("https://example.test"),base,nullptr,false); check(waitForLibrary(subject),"registry snapshot loaded");
        check(Ota::save(target,"unknown installed executable",&error),"unverifiable destination fixture");
        QStringList retained;
        for (int i=0;i<(byteLimit ? 1 : 2);++i) {
            const auto directory=base+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
            check(QDir().mkpath(directory) && Ota::saveJson(directory+"/install.json",{{"destination",target}},&error) &&
                Ota::save(directory+"/unknown.txt","keep",&error),"preserve ambiguous installation and unknown content");
            QFile staged(directory+"/bookorbit.next"); check(staged.open(QIODevice::WriteOnly) && staged.resize(byteLimit ? 33*1024*1024 : 52),"bounded sparse recovery fixture");
            retained.append(directory);
        }
        UpdateManager manager(executor,&subject,base,target);
        check(waitUntil([&] { return manager.state()!="recovering"; }),"protected recovery inventory completes");
        UpdateManagerCheck::ui(manager,"available"); manager.download();
        check(waitUntil([&] { return manager.state()!="verifying"; }) && manager.state()=="error" && manager.message().contains("blocked"),
            "count and byte limits block new downloads before creating another attempt");
        check(QDir(base+"/update").entryList({"attempt-*"},QDir::Dirs|QDir::NoDotAndDotDot).size()==retained.size(),"admission limit never deletes a protected attempt");
        for (const auto &directory:retained) check(Ota::read(directory+"/unknown.txt",100)=="keep" && QFile::exists(directory+"/bookorbit.next"),"ambiguous recovery and unknown files remain intact");
    }
}

int main(int argc,char **argv) {
    if(qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication app(argc,argv); QTemporaryDir temp; check(temp.isValid(),"temporary root");
    const auto root=temp.path(); QString error;
    // Optionally validate a release artifact using the compiled production trust key.
    if(argc>=2) {
        const QString path=QString::fromLocal8Bit(argv[1]);
        QJsonObject release;
        check(Ota::stageArchive(path,root+"/release.next",Ota::version(),&release,&error),"signed release stages with the compiled key");
        check(Ota::save(root+"/release.app","previous executable",&error),"release installation fixture");
        check(Ota::install(root+"/release.next",root+"/release.app",release).state==Ota::InstallState::Complete,"signed release installs into isolated storage");
        check(Ota::hashFile(root+"/release.app")==release["sha256"].toString(),"installed release matches signed checksum");
        Zip zip(path);
        const auto signature = zip.read("release.sig", 64);
        const auto metadata = zip.read("release.json", 65536);
        auto damaged = signature;
        damaged[0] ^= 1;
        check(!Ota::verifyManifest(metadata, damaged, &release, &error), "modified release signature rejected");
#ifdef BOOKORBIT_TEST_HTTP
        // Recovery can try the release manifest and a fallback receipt. Measure
        // the seven symbol lookups separately from the entire verification.
        constexpr int rounds = 128;
        Ota::manifestLookupNs = 0;
        QElapsedTimer timer;
        timer.start();
        bool valid = true;
        for (int i = 0; i < rounds; ++i) {
            valid &= Ota::verifyManifest(metadata, signature, &release, &error);
            valid &= !Ota::verifyManifest(metadata, damaged, &release, &error);
        }
        const auto elapsed = timer.nsecsElapsed();
        check(valid, "repeated verification accepts signed metadata and rejects changed signatures");
        std::printf("MEASURE: ota_verify calls=%d lookup_ns=%lld total_ns=%lld lookup_percent=%.3f\n",
                    rounds * 2, static_cast<long long>(Ota::manifestLookupNs), static_cast<long long>(elapsed),
                    100.0 * Ota::manifestLookupNs / qMax<qint64>(1, elapsed));
#endif
    }
    check(Ota::newer("1.10.0","1.9.0") && !Ota::newer("1.0.0","1.0.0") && !Ota::newer("1.0.0","2.0.0"),"numeric version ordering");
    for(const auto *v:{"v1.0.0","1.0","01.0.0","1.0.0-rc.1","1.0.0\n","9999999.0.0"}) check(!Ota::validVersion(v),"reject invalid version");
    check(Ota::save(root+"/valid.zip",archive("client.app","payload"),&error),"write fixture");
    Zip valid(root+"/valid.zip");
    check(valid.extract("client.app",root+"/out",7,&error)&&Ota::read(root+"/out",7)=="payload","bounded ZIP extraction");
    check(!valid.extract("client.app",root+"/out",8,&error)&&Ota::read(root+"/out",7)=="payload","size mismatch preserves output");
    const QByteArray boundary=QByteArray(15,'a')+QByteArray(65521,'b')+'c';
    auto packed=deflateData(QByteArray(15,'a'),Z_SYNC_FLUSH);
    check(packed.size()==10,"fixture prefix saves five bytes before stored block");
    packed+=char(0); put16(packed,65521); put16(packed,quint16(~65521)); packed+=QByteArray(65521,'b');
    packed+=char(1); put16(packed,1); put16(packed,quint16(~1)); packed+='c';
    check(boundary.size()==65537 && packed.size()==65542,"fixture exhausts both 64 KiB buffers with six compressed bytes remaining");
    check(Ota::save(root+"/deflated.zip",archive("client.app",boundary,packed),&error),"write DEFLATE boundary fixture");
    Zip deflated(root+"/deflated.zip");
    check(deflated.read("client.app",boundary.size())==boundary,"single-buffer decoder validates boundary fixture and CRC");
    check(deflated.extract("client.app",root+"/inflated",boundary.size(),&error) && Ota::read(root+"/inflated",boundary.size())==boundary,"streaming DEFLATE crosses exhausted input/output boundary");
    auto rejectDeflate=[&](const QByteArray &data,const QByteArray &compressed,const char *label) {
        check(Ota::save(root+"/invalid-deflate.zip",archive("client.app",data,compressed),&error),"write invalid DEFLATE fixture");
        Zip zip(root+"/invalid-deflate.zip");
        check(!zip.extract("client.app",root+"/inflated",data.size(),&error) && Ota::read(root+"/inflated",boundary.size())==boundary,label);
    };
    rejectDeflate(boundary,packed.left(packed.size()-1),"truncated DEFLATE preserves output");
    rejectDeflate(boundary,packed+char(0),"trailing compressed data rejected");
    auto invalidBlock=packed; invalidBlock[13]^=1;
    rejectDeflate(boundary,invalidBlock,"invalid DEFLATE block rejected");
    auto badCrc=packed; badCrc[badCrc.size()-1]='d';
    rejectDeflate(boundary,badCrc,"DEFLATE CRC mismatch preserves output");
    rejectDeflate(boundary.left(boundary.size()-1),packed,"DEFLATE expansion past declared size rejected");
    const QByteArray expanded(3*65536,'x');
    check(Ota::save(root+"/expanded.zip",archive("client.app",expanded,deflateData(expanded)),&error),"write compressed multi-buffer fixture");
    Zip expanding(root+"/expanded.zip");
    check(expanding.extract("client.app",root+"/expanded",expanded.size(),&error) && Ota::read(root+"/expanded",expanded.size())==expanded,"drain multiple output buffers from one compressed block");
    auto broken=archive("client.app","payload"); broken[40]^=1;
    check(Ota::save(root+"/broken.zip",broken,&error),"write corrupt fixture");
    Zip damaged(root+"/broken.zip");
    check(!damaged.extract("client.app",root+"/out",7,&error)&&Ota::read(root+"/out",7)=="payload","CRC mismatch preserves output");
    Ota::save(root+"/escape.zip",archive("../escape","payload"),&error); Zip escape(root+"/escape.zip");
    check(!escape.extract("../escape",root+"/out",7,&error),"ZIP traversal rejected");
    check(!valid.extract("client.app",root+"/out",33*1024*1024,&error),"ZIP expansion bound");
    check(QFile::link(root+"/out",root+"/link"),"create symlink fixture");
    check(!valid.extract("client.app",root+"/link",7,&error) && !Ota::save(root+"/link","bad",&error),"symlink destination rejected");
    QJsonObject manifest;
    check(!Ota::verifyManifest("{}",QByteArray(64,'x'),&manifest,&error),"untrusted manifest rejected");
    QByteArray executable(52,0); executable.replace(0,6,QByteArray("\177ELF\1\1",6)); executable[18]=40;
    const auto target=root+"/bookorbit.app", staged=root+"/bookorbit.next";
    check(Ota::save(target,"old version",&error) && Ota::save(staged,executable,&error),"installation fixture");
    QJsonObject record{{"bytes",executable.size()},{"sha256",Ota::hashFile(staged)}};
    check(!Ota::stageArchive(root+"/valid.zip",staged,"1.1.5",&manifest,&error) && Ota::read(target,100)=="old version","unsigned ZIP never replaces installed application");
    check(Ota::install(staged,root+"/link",record).state==Ota::InstallState::FailedBeforeReplace,"installation rejects symlink destination");
    auto corrupted=record; corrupted["sha256"]=QString(64,'0');
    check(Ota::install(staged,target,corrupted).state==Ota::InstallState::FailedBeforeReplace && Ota::read(target,100)=="old version","recheck before replacement preserves old executable on corruption");
#ifdef BOOKORBIT_FSYNC_CHECK
    {
        SyncTrace trace;
        trace.target=target; trace.staged=staged;
        syncTrace=&trace;
        setFault({.sync=SyncFailure::File});
        check(Ota::install(staged,target,record).state==Ota::InstallState::FailedBeforeReplace && Ota::read(target,100)=="old version" && QFile::exists(staged),"file fsync failure preserves installed and staged executables");
        check(trace.calls==QStringList{"file"},"failed file sync never advances to directory sync");
        trace.calls.clear(); setFault({.sync=SyncFailure::Directory,.target=target});
        check(Ota::install(staged,target,record).state==Ota::InstallState::ReplacedUnconfirmed && Ota::read(target,100)==executable && QFile::exists(staged),"directory fsync failure reports unconfirmed replacement and retains staged executable");
        check(trace.calls==QStringList{"file","directory"} && trace.targetAtDirectorySync==executable && trace.stagedAtDirectorySync,"sync directory after replacement and before staged cleanup");
        syncTrace=nullptr; setFault();
        const auto installed = fileStamp(target);
        check(QFile::copy(target, target + ".swap"), "prepare the same bytes under a different inode");
        setFault({.sync = SyncFailure::ReplaceName, .target = target});
        const auto outcome = Ota::finishInstall(staged, target, record);
        setFault();
        check(outcome.state == Ota::InstallState::ReplacedUnconfirmed && QFile::exists(staged) &&
              fileStamp(target) != installed && Ota::read(target, 100) == executable,
              "changing the installed name at directory sync prevents staging cleanup");
    }
    check(Ota::save(target,"old version",&error),"restore atomic replacement fixture");
#endif
    QFile running(target); check(running.open(QIODevice::ReadOnly),"hold running inode open");
    check(Ota::install(staged,target,record).state==Ota::InstallState::Complete,"replace application atomically");
    check(running.readAll()=="old version" && Ota::read(target,100)==executable,"open inode remains valid while new path has new content");
    check(!QFile::exists(staged) && QFileInfo(target).isExecutable(),"installed executable permissions and staged cleanup");
    const auto ownerOnly=QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner;
    check(QFile::setPermissions(target,ownerOnly) && Ota::save(staged,executable,&error),"existing executable with owner-only permissions");
    check(Ota::install(staged,target,record).state==Ota::InstallState::Complete,"replace an already executable application");
    const auto mode=QFileInfo(target).permissions();
    check((mode&QFileDevice::ExeOwner) && !(mode&(QFileDevice::ReadGroup|QFileDevice::WriteGroup|QFileDevice::ExeGroup|QFileDevice::ReadOther|QFileDevice::WriteOther|QFileDevice::ExeOther)),"preserve existing execute permissions instead of forcing chmod 0755");
    check(!QFile::exists(root+"/runtime") && !QFile::exists(root+"/update/state.json"),"no slots or rollback state created");
#ifdef Q_OS_LINUX
    check(Ota::isRunningExecutable(QCoreApplication::applicationFilePath()),"running executable confirmed through procfs");
#endif
    check(!Ota::isRunningExecutable(target) && !Ota::isRunningExecutable(root+"/link") && !Ota::isRunningExecutable({}),"unrelated, symlink and missing executable paths rejected");
    FileExecutor executor;
    Client client(executor,QUrl("https://example.test"),root,nullptr,false); check(waitForLibrary(client),"registry snapshot loaded");
    check(client.prepareUpdate() && client.busy(),"installation locks client operations");
    client.cancelUpdate(); check(!client.busy(),"cancel releases installation lock");
    const auto abandoned=root+"/update/attempt-01234567-89ab-4cde-8abc-0123456789ab",unknown=root+"/update/attempt-foreign";
    check(QDir().mkpath(abandoned) && QDir().mkpath(unknown) && Ota::save(abandoned+"/archive.zip","owned stale file",&error) &&
          Ota::save(unknown+"/archive.zip","unrelated file",&error),"create owned and unknown update directories");
    UpdateManager updater(executor,&client,root,target);
    bool cleanupDone=false;
    executor.submit(&app,[](const FileCancellation &) { return true; },[&](bool,bool) { cleanupDone=true; });
    check(waitUntil([&] { return cleanupDone; }) && !QFile::exists(abandoned+"/archive.zip") && Ota::read(unknown+"/archive.zip",100)=="unrelated file",
          "startup cleanup removes owned UUID attempts and preserves unknown directories");
#ifdef BOOKORBIT_FSYNC_CHECK
    for(const auto state:{Ota::InstallState::FailedBeforeReplace,Ota::InstallState::ReplacedUnconfirmed,
                          Ota::InstallState::InstalledCleanupPending,Ota::InstallState::Complete}) {
        const auto directory=root+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
        check(QDir().mkpath(directory) && Ota::save(directory+"/bookorbit.next",executable,&error) && Ota::save(target,"old version",&error),"manager install fixture");
        const auto syncStaged=directory+"/bookorbit.next";
        const auto fault=state==Ota::InstallState::FailedBeforeReplace ? SyncFailure::File :
                    state==Ota::InstallState::ReplacedUnconfirmed ? SyncFailure::Directory : SyncFailure::None;
        setFault({.sync=fault,.target=target,.unlinkPath=state==Ota::InstallState::InstalledCleanupPending ? syncStaged : QString{}});
        {
            UpdateManager manager(executor,&client,root,target);
            bool drained=false;
            executor.submit(&app,[](const FileCancellation &) { return true; },[&](bool,bool) { drained=true; });
            check(waitUntil([&] { return drained; }),"manager recovery settles");
            UpdateManagerCheck::install(manager,directory,record);
            check(waitUntil([&] { return manager.state()!="installing"; }),"real installer result reaches manager");
            const auto expected=state==Ota::InstallState::FailedBeforeReplace ? "ready" :
                                state==Ota::InstallState::ReplacedUnconfirmed ? "unconfirmed" :
                                state==Ota::InstallState::InstalledCleanupPending ? "cleanup_pending" : "installed";
            check(manager.state()==expected && !client.busy(),"manager publishes correct result and releases client");
            if(state==Ota::InstallState::FailedBeforeReplace)
                check(QFile::exists(directory+"/install.json"),"application fsync failure is tested after the intent was durably written");
            check(Ota::read(target,100)==(state==Ota::InstallState::FailedBeforeReplace ? QByteArray("old version") : executable),"manager preserves actual replacement outcome");
            check(QFile::exists(syncStaged)==(state!=Ota::InstallState::Complete),"manager never discards staged executable on an incomplete install");
            setFault();
            if(state==Ota::InstallState::ReplacedUnconfirmed || state==Ota::InstallState::InstalledCleanupPending) {
                if(state==Ota::InstallState::ReplacedUnconfirmed) {
                    check(Ota::save(target,"unexpected executable",&error),"change destination before confirmation");
                    UpdateManagerCheck::install(manager,directory,record,true);
                    check(waitUntil([&] { return manager.state()!="installing"; }) && manager.state()=="unconfirmed" && QFile::exists(syncStaged),"mismatched destination blocks cleanup");
                    check(Ota::save(target,executable,&error),"restore destination for confirmation");
                }
                UpdateManagerCheck::install(manager,directory,record,true);
                check(waitUntil([&] { return manager.state()=="installed"; }) && !QFile::exists(syncStaged),"confirmation or cleanup retry finishes without replacing again");
            }
        }
        bool drained=false;
        executor.submit(&app,[](const FileCancellation &) { return true; },[&](bool,bool) { drained=true; });
        check(waitUntil([&] { return drained; }),"worker drains after manager destruction");
        if(state==Ota::InstallState::FailedBeforeReplace) {
            // A failed replacement must remain protected after destruction.
            check(QFile::exists(syncStaged),"failed-before-replace attempt survives manager destruction");
        }
    }
    for(const bool confirm:{false,true}) {
        const auto directory=root+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto installed=confirm ? executable : QByteArray("old version");
        check(QDir().mkpath(directory) && Ota::save(directory+"/bookorbit.next",executable,&error) &&
              Ota::save(directory+"/release.json","test metadata",&error) && Ota::save(target,installed,&error),"intent persistence failure fixture");
        {
            UpdateManager manager(executor,&client,root,target);
            check(waitUntil([&] { return manager.state()!="recovering"; }),"intent failure recovery settles");
            setFault({.sync=SyncFailure::File,.target=directory+"/install.json"});
            UpdateManagerCheck::install(manager,directory,record,confirm);
            check(waitUntil([&] { return manager.state()!="installing"; }) && manager.state()==(confirm ? "unconfirmed" : "ready") &&
                  !client.busy() && Ota::read(target,100)==installed && QFile::exists(directory+"/bookorbit.next"),
                  "intent persistence failure keeps the correct stage and both executable copies");
            setFault();
        }
        bool drained=false;
        executor.submit(&app,[](const FileCancellation &) { return true; },[&](bool,bool) { drained=true; });
        check(waitUntil([&] { return drained; }) && QFile::exists(directory+"/bookorbit.next"),"intent failure remains non-destructive after manager destruction");
    }
#endif
    if(argc>=2) {
        const auto directory=root+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
        check(QDir().mkpath(directory),"recovery attempt directory");
        QJsonObject release; Zip archive(QString::fromLocal8Bit(argv[1]));
        check(Ota::stageArchive(QString::fromLocal8Bit(argv[1]),directory+"/bookorbit.next",Ota::version(),&release,&error) &&
              Ota::save(directory+"/release.json",archive.read("release.json",65536),&error) &&
              Ota::save(directory+"/release.sig",archive.read("release.sig",64),&error),"persist test-signed recovery metadata");
#ifdef BOOKORBIT_FSYNC_CHECK
        {
            UpdateManager manager(executor,&client,root,target);
            check(waitUntil([&] { return manager.state()!="recovering"; }),"recovery discovery completes");
            setFault({.sync=SyncFailure::Directory,.target=target});
            UpdateManagerCheck::install(manager,directory,release);
            check(waitUntil([&] { return manager.state()=="unconfirmed"; }),"signed package reaches unconfirmed replacement");
            setFault();
        }
        check(Ota::saveJson(directory+"/install.json",{{"destination",target}},&error),"legacy destination-only installation intent");
        {
            UpdateManager restarted(executor,&client,root,target);
            check(waitUntil([&] { return restarted.state()!="recovering"; }) && restarted.state()=="unconfirmed" && QFile::exists(directory+"/bookorbit.next"),"startup retains and re-verifies signed unconfirmed legacy installation");
            check(QFile::remove(directory+"/bookorbit.next"),"O01 lose staged copy after replacement");
            const auto receipt=Ota::read(directory+"/install.json",128*1024);
            restarted.check();
            restarted.download();
            check(!receipt.isEmpty() && restarted.state()=="unconfirmed" && Ota::read(directory+"/install.json",128*1024)==receipt,
                  "O01 missing file after replacement keeps the receipt and blocks another download");
            UpdateManagerCheck::install(restarted,directory,release,true);
            check(waitUntil([&] { return restarted.state()=="installed"; }) && !QFile::exists(directory),"restart confirmation cleans only a confirmed installation");
        }
        for(const auto *failure:{"unknown","release.json","release.sig","install.json","directory"}) {
            const auto retry=root+"/update/attempt-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
            check(QDir().mkpath(retry) && Ota::stageArchive(QString::fromLocal8Bit(argv[1]),retry+"/bookorbit.next",Ota::version(),&release,&error) &&
                  Ota::save(retry+"/release.json",archive.read("release.json",65536),&error) && Ota::save(retry+"/release.sig",archive.read("release.sig",64),&error),
                  "signed metadata cleanup fixture");
            check(Ota::save(target,"old version",&error),"prepare a destination that still needs replacement");
            if(QString(failure)=="unknown") check(Ota::save(retry+"/unknown.txt","keep",&error),"unknown content prevents directory cleanup");
            else if(QString(failure)=="directory") setFault({.rmdirPath=retry});
            else setFault({.unlinkPath=retry+"/"+failure});
            {
                UpdateManager manager(executor,&client,root,target);
                check(waitUntil([&] { return manager.state()!="recovering"; }),"metadata cleanup recovery settles");
                UpdateManagerCheck::install(manager,retry,release);
                check(waitUntil([&] { return manager.state()!="installing"; }) && manager.state()=="cleanup_pending" &&
                      !QFile::exists(retry+"/bookorbit.next") && Ota::hashFile(target)==release["sha256"].toString(),
                      "metadata cleanup error retains the confirmed installed application");
            }
            setFault();
            if(QString(failure)=="unknown") {
                const auto receipt=QJsonDocument::fromJson(Ota::read(retry+"/install.json",128*1024)).object();
                auto damaged=receipt; damaged["signature"]=QString::fromLatin1(QByteArray(64,0).toBase64());
                check(Ota::saveJson(retry+"/install.json",damaged,&error),"tampered fallback receipt fixture");
                {
                    UpdateManager rejected(executor,&client,root,target);
                    check(waitUntil([&] { return rejected.state()!="recovering"; }) && rejected.state()=="idle" &&
                          Ota::hashFile(target)==release["sha256"].toString() && QFile::exists(retry+"/install.json") &&
                          Ota::read(retry+"/unknown.txt",100)=="keep","invalid receipt signature never authorizes cleanup or loses data");
                }
                check(Ota::saveJson(retry+"/install.json",receipt,&error),"restore the original signed receipt");
            }
            {
                UpdateManager restarted(executor,&client,root,target);
                check(waitUntil([&] { return restarted.state()!="recovering"; }) && restarted.state()=="unconfirmed",
                      "partial metadata cleanup remains recoverable after restart");
                if(QString(failure)=="unknown") {
                    check(Ota::read(retry+"/unknown.txt",100)=="keep","cleanup never removes unknown content");
                    check(QFile::remove(retry+"/unknown.txt"),"remove the external cleanup obstacle");
                }
                UpdateManagerCheck::install(restarted,retry,release,true);
                check(waitUntil([&] { return restarted.state()=="installed"; }) && !QFile::exists(retry),
                      "recovered metadata cleanup completes without replacing the application");
            }
        }
#endif
    }
    const auto package=argc>=2 ? QString::fromLocal8Bit(argv[1]) : root+"/valid.zip";
    const auto attempt=[&](const QString &name) {
        const auto directory=root+"/update/attempt-"+name;
        check(QDir().mkpath(directory) && QFile::copy(package,directory+"/archive.zip"),"create isolated verification attempt");
        return directory;
    };
    {
        WorkerGate gate(executor,&app);
        check(waitUntil([&] { return gate.entered->load(); }),"hold OTA worker");
        const auto old=attempt("cancelled"); UpdateManagerCheck::verify(updater,old);
        int ticks=0; QTimer timer; QObject::connect(&timer,&QTimer::timeout,[&] { ++ticks; }); timer.start(5);
        check(updater.state()=="verifying" && waitUntil([&] { return ticks>=5; }),"OTA verification publishes state while GUI remains responsive");
        updater.cancel(); check(updater.state()=="available","verification can be cancelled before worker starts");
        WorkerGate next(executor,&app);
        const auto fresh=attempt("fresh"); UpdateManagerCheck::verify(updater,fresh);
        gate.open(); check(waitUntil([&] { return next.entered->load(); }),"old cancelled result drains");
        QCoreApplication::processEvents();
        check(updater.state()=="verifying" && !QFile::exists(old+"/bookorbit.next") && QFile::exists(fresh+"/archive.zip"),
              "cancelled verification cannot mark a new candidate ready or remove its files");
        next.open(); check(waitUntil([&] { return updater.state()!="verifying"; }),"fresh OTA verification completes");
        check(updater.state()==(argc>=2 ? "ready" : "error"),"only the current verified signed package becomes ready");
    }
    {
        WorkerGate gate(executor,&app);
        check(waitUntil([&] { return gate.entered->load(); }),"hold timed-out verification");
        const auto expired=attempt("timeout"); UpdateManagerCheck::verify(updater,expired);
        UpdateManagerCheck::timeout(updater); check(updater.state()=="error","overall timeout cancels package verification");
        bool drained=false;
        executor.submit(&app,[](const FileCancellation &) { return true; },[&](bool,bool) { drained=true; });
        gate.open(); check(waitUntil([&] { return drained; }) && updater.state()=="error" && !QFile::exists(expired+"/bookorbit.next"),
                           "late verification after timeout never publishes ready and removes its own files");
    }
    if (argc>=5) recoveryMatrix(root,QString::fromLocal8Bit(argv[1]),QString::fromLocal8Bit(argv[2]),QString::fromLocal8Bit(argv[3]),QString::fromLocal8Bit(argv[4]));
    closeDuringRequest(executor,client,root);
    closeOnDiagnosticFailure(root + "/diagnostic-shutdown");
    cacheRegressions(executor,client,root);
    check(!updateDeviceError().isEmpty(),"real desktop backend disallows PocketBook installation");
    check(QDir().mkpath(root+"/update") && Ota::save(root+"/update/bookorbit.next",executable,&error),"verified PocketBook executable staged for desktop guard");
    UpdateManagerCheck::ready(updater,record);
    const auto previous=Ota::hashFile(target), own=Ota::hashFile(QCoreApplication::applicationFilePath());
    check(!updater.canInstall(),"ready PocketBook package exposes no desktop install action");
    updater.install();
    check(updater.message()==updateDeviceError().text() && !client.busy() && Ota::hashFile(target)==previous && Ota::hashFile(QCoreApplication::applicationFilePath())==own && QFile::exists(root+"/update/bookorbit.next"),"desktop install rejected before touching executable or staged package");
    {
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("client",&client);
        engine.rootContext()->setContextProperty("updateManager",&updater);
        engine.rootContext()->setContextProperty("screenWidth",600);
        engine.rootContext()->setContextProperty("screenHeight",800);
        engine.load(QUrl("qrc:/Main.qml"));
        check(!engine.rootObjects().isEmpty(),"production QML loaded for desktop install guard");
        auto *window=engine.rootObjects().first();
        check(QMetaObject::invokeMethod(window,"editConnection"),"open OTA settings");
        auto *button=window->findChild<QObject*>("installUpdateButton");
        check(button && !button->property("visible").toBool(),"install action hidden for ready package on desktop");
        UpdateManagerCheck::ui(updater,"available");
        QEventLoop availableLayout; QTimer::singleShot(100,&availableLayout,&QEventLoop::quit); availableLayout.exec();
        check(QMetaObject::invokeMethod(window,"showUpdates"),"open update actions above long release notes");
        QEventLoop layout; QTimer::singleShot(100,&layout,&QEventLoop::quit); layout.exec();
        auto *checkButton=window->findChild<QQuickItem*>("checkUpdateButton");
        auto *downloadButton=window->findChild<QQuickItem*>("downloadUpdateButton");
        auto *notes=window->findChild<QQuickItem*>("updateNotes");
        check(checkButton && downloadButton && notes && downloadButton->isVisible(),"download action appears for available update");
        check(checkButton->y()+checkButton->height() <= downloadButton->y() && downloadButton->y()+downloadButton->height() <= notes->y(),
            "download action follows update check above long notes");
        check(downloadButton->mapToScene(QPointF()).y() >= 0 && downloadButton->mapToScene(QPointF(0,downloadButton->height())).y() < 800,
            "update notification scrolls download action into viewport");
        UpdateManagerCheck::ui(updater,"ready");
        button->setProperty("visible",true);
        QEventLoop readyLayout; QTimer::singleShot(100,&readyLayout,&QEventLoop::quit); readyLayout.exec();
        auto *installButton=qobject_cast<QQuickItem*>(button);
        check(checkButton->y()+checkButton->height() <= installButton->y() && installButton->y()+installButton->height() <= notes->y(),
            "install action follows update check above release notes");
        check(checkButton->mapToScene(QPointF()).y() >= 0 && checkButton->mapToScene(QPointF(0,checkButton->height())).y() < 800,
            "ready state scrolls to update controls instead of the end of release notes");
    }
    check(!QFile::exists(client.diagnosticLogPath()),"diagnostics off writes no log");
    check(client.setDiagnosticLogging(true),"enable diagnostics");
    updater.windowReady(); updater.install(); updater.check();
    auto log=Ota::read(client.diagnosticLogPath(),128*1024);
    check(log.contains("ota.context") && log.contains("ota.install.requested") && log.contains("ota.install.blocked") && log.contains("ota.check.ignored"),"OTA context, user action and install denial reach the enabled log");
    qint64 sequence=0;
    for(const auto &line:log.split('\n')) {
        if(line.isEmpty()) continue;
        const auto entry=QJsonDocument::fromJson(line).object();
        check(!entry.isEmpty() && entry["seq"].toInteger()>sequence && entry.contains("elapsedMs") && entry.contains("pid") && entry.contains("version"),"diagnostic events have time, identity and monotonic order");
        sequence=entry["seq"].toInteger();
    }
    check(client.setDiagnosticLogging(false),"disable diagnostics");
    log=Ota::read(client.diagnosticLogPath(),128*1024);
    check(log.contains("diagnostics disabled"),"disabling logging is recorded");
    updater.install(); check(Ota::read(client.diagnosticLogPath(),128*1024)==log,"disabled diagnostics do not append OTA events");
    client.setDiagnosticLogging(true);
    check(Ota::save(client.diagnosticLogPath(),QByteArray(129*1024,'x'),&error),"rotation fixture");
    client.logDiagnostic("rotation.check");
    check(QFileInfo(client.diagnosticLogPath()+".1").size()==129*1024 && Ota::read(client.diagnosticLogPath(),4096).contains("rotation.check"),"bounded log rotates and continues writing");
    QFile::remove(client.diagnosticLogPath()); QDir().mkdir(client.diagnosticLogPath());
    client.logDiagnostic("write.failure"); check(!client.diagnosticError().isEmpty(),"unwritable log has visible error");
    QDir().rmdir(client.diagnosticLogPath()); client.logDiagnostic("write.recovered");
    check(client.diagnosticError().isEmpty() && Ota::read(client.diagnosticLogPath(),4096).contains("write.recovered"),"logging resumes after storage recovery");
    return 0;
}
