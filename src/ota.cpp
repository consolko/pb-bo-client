#include "ota.h"
#include "zip.h"
#include "file_work.h"
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QFileInfo>
#include <QDir>
#ifdef BOOKORBIT_TEST_HTTP
#include <QElapsedTimer>
#endif
#include <QLibrary>
#include <QRegularExpression>
#include <QSaveFile>
#include <QVersionNumber>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <cerrno>
#include <cstring>

#ifndef BOOKORBIT_VERSION
#define BOOKORBIT_VERSION "1.1.0"
#endif
#ifndef BOOKORBIT_UPDATE_PUBLIC_KEY
#define BOOKORBIT_UPDATE_PUBLIC_KEY ""
#endif

namespace Ota {
static bool fail(QString *error, const QString &text) { if(error) *error=text; return false; }
QString version() { return QStringLiteral(BOOKORBIT_VERSION); }
const char *buildInfo() {
    return "BOOKORBIT_BUILD_INFO:{\"version\":\"" BOOKORBIT_VERSION "\",\"publicKey\":\"" BOOKORBIT_UPDATE_PUBLIC_KEY "\",\"schema\":3}";
}
bool validVersion(const QString &v) {
    static const QRegularExpression re("^(0|[1-9][0-9]{0,5})\\.(0|[1-9][0-9]{0,5})\\.(0|[1-9][0-9]{0,5})$");
    const auto match=re.match(v); return match.hasMatch() && match.capturedLength()==v.size();
}
bool newer(const QString &a, const QString &b) {
    return validVersion(a) && validVersion(b) && QVersionNumber::compare(QVersionNumber::fromString(a),QVersionNumber::fromString(b))>0;
}
QByteArray publicKey() { return QByteArray::fromHex(BOOKORBIT_UPDATE_PUBLIC_KEY); }
QByteArray read(const QString &path, qint64 limit) {
    const auto stamp = fileStamp(path);
    QFile file(path);
    if (!stamp.valid || stamp.bytes > limit || !file.open(QIODevice::ReadOnly) || fileStamp(file.handle()) != stamp) return {};
    const auto bytes = file.read(limit + 1);
    if (bytes.size() != stamp.bytes || fileStamp(file.handle()) != stamp || fileStamp(path) != stamp) return {};
    return bytes;
}
QString hashFile(const QString &path) {
    return QString::fromLatin1(digestFile(path,activeFileCancellation));
}

bool safeDirectory(const QString &path) {
    const QFileInfo info(path);
    return info.isDir() && !info.isSymLink() && info.canonicalFilePath()==info.absoluteFilePath();
}
bool isRunningExecutable(const QString &path) {
#ifdef Q_OS_LINUX
    const QFileInfo info(path);
    return !path.isEmpty() && info.isFile() && !info.isSymLink() &&
        info.canonicalFilePath()==path && QCoreApplication::applicationFilePath()==path &&
        QFileInfo("/proc/self/exe").canonicalFilePath()==path;
#else
    Q_UNUSED(path)
    return false;
#endif
}
static InstallResult commit(QSaveFile &file) {
    const auto result=commitFile(file);
    const auto state=result.state==FileCommitState::Complete ? InstallState::Complete :
        result.state==FileCommitState::ReplacedUnconfirmed ? InstallState::ReplacedUnconfirmed : InstallState::FailedBeforeReplace;
    return {state,result.detail};
}

bool save(const QString &path, const QByteArray &data, QString *error) {
    const QFileInfo info(path);
    if (!safeDirectory(info.absolutePath()) || info.isSymLink()) return fail(error,"Unsafe update path");
    QSaveFile f(path); f.setDirectWriteFallback(false);
    if (!f.open(QIODevice::WriteOnly) || f.write(data)!=data.size()) return fail(error,f.errorString());
    const auto result=commit(f);
    return result.state==InstallState::Complete || fail(error,result.detail);
}
bool saveJson(const QString &path, const QJsonObject &data, QString *error) {
    return save(path,QJsonDocument(data).toJson(QJsonDocument::Compact),error);
}

// Use the firmware's OpenSSL 3 EVP ABI. No private Qt SSL API or bundled crypto.
struct evp_pkey_st; struct evp_md_ctx_st; struct evp_md_st; struct evp_pkey_ctx_st; struct engine_st;
bool verifyManifest(const QByteArray &data, const QByteArray &sig,QJsonObject *out,QString *error) {
    const QByteArray key=publicKey();
    if (key.size()!=32 || sig.size()!=64 || data.isEmpty() || data.size()>65536) return fail(error,"Missing or invalid update signature");
#ifdef BOOKORBIT_TEST_HTTP
    QElapsedTimer lookup;
    lookup.start();
#endif
    QLibrary crypto("crypto",3);
    const auto nid=reinterpret_cast<int(*)(const char*)>(crypto.resolve("OBJ_txt2nid"));
    const auto makeKey=reinterpret_cast<evp_pkey_st*(*)(int,engine_st*,const unsigned char*,size_t)>(crypto.resolve("EVP_PKEY_new_raw_public_key"));
    const auto freeKey=reinterpret_cast<void(*)(evp_pkey_st*)>(crypto.resolve("EVP_PKEY_free"));
    const auto makeCtx=reinterpret_cast<evp_md_ctx_st*(*)()>(crypto.resolve("EVP_MD_CTX_new"));
    const auto freeCtx=reinterpret_cast<void(*)(evp_md_ctx_st*)>(crypto.resolve("EVP_MD_CTX_free"));
    const auto init=reinterpret_cast<int(*)(evp_md_ctx_st*,evp_pkey_ctx_st**,const evp_md_st*,engine_st*,evp_pkey_st*)>(crypto.resolve("EVP_DigestVerifyInit"));
    const auto verify=reinterpret_cast<int(*)(evp_md_ctx_st*,const unsigned char*,size_t,const unsigned char*,size_t)>(crypto.resolve("EVP_DigestVerify"));
#ifdef BOOKORBIT_TEST_HTTP
    manifestLookupNs += lookup.nsecsElapsed();
#endif
    if(!nid||!makeKey||!freeKey||!makeCtx||!freeCtx||!init||!verify) return fail(error,"OpenSSL Ed25519 unavailable");
    auto *pk=makeKey(nid("ED25519"),nullptr,reinterpret_cast<const unsigned char*>(key.constData()),key.size());
    auto *ctx=makeCtx();
    const bool valid=pk && ctx && init(ctx,nullptr,nullptr,nullptr,pk)==1 &&
        verify(ctx,reinterpret_cast<const unsigned char*>(sig.constData()),sig.size(),reinterpret_cast<const unsigned char*>(data.constData()),data.size())==1;
    if(ctx) freeCtx(ctx);
    if(pk) freeKey(pk);
    if(!valid) return fail(error,"Update signature does not match");
    QJsonParseError parse;
    const auto document=QJsonDocument::fromJson(data,&parse); const auto m=document.object();
    static const QRegularExpression sha("\\A[a-f0-9]{64}\\z");
    if(parse.error!=QJsonParseError::NoError || !document.isObject() || m["schema"]!=3 ||
       m["product"]!="bookorbit-pocketbook" || !validVersion(m["version"].toString()) ||
       m["tag"].toString()!="v"+m["version"].toString() || m["target"]!="PB634" ||
       m["firmware"]!="U634.6.10.3425" || m["abi"]!="armv7-softfp" ||
       m["layout"]!="single-app" || m["dataFormat"]!=1 ||
       !sha.match(m["sha256"].toString()).hasMatch() || m["bytes"].toDouble()<52 ||
       m["bytes"].toDouble()>maxClient || m["bytes"].toDouble()!=m["bytes"].toInteger()) return fail(error,"Incompatible update manifest");
    *out=m; return true;
}
static bool elf(const QString &path) {
    QFile f(path); if(!f.open(QIODevice::ReadOnly)) return false;
    const auto b=f.read(52);
    return b.size()==52 && b.startsWith(QByteArray("\177ELF",4)) && b[4]==1 && b[5]==1 &&
        u16(b,18)==40 && (u32(b,36)&0x400)==0; // Reject hard-float ELF ABI.
}
bool validCandidate(const QString &path, const QJsonObject &manifest) {
    const QFileInfo file(path);
    const auto stamp=fileStamp(path);
    return safeDirectory(file.absolutePath()) && file.isFile() && !file.isSymLink() && stamp.valid &&
        stamp.bytes==manifest["bytes"].toInteger() && elf(path) &&
        hashFile(path)==manifest["sha256"].toString() && fileStamp(path)==stamp;
}
bool stageArchive(const QString &archive,const QString &destination,const QString &expected,QJsonObject *manifest,QString *error) {
    Zip zip(archive); QJsonObject m;
    if(!verifyManifest(zip.read("release.json",65536),zip.read("release.sig",64),&m,error)) return false;
    if(m["version"].toString()!=expected) return fail(error,"Release and package do not match");
    if(!safeDirectory(QFileInfo(destination).absolutePath()) || QFileInfo(destination).isSymLink()) return fail(error,"Unsafe update path");
    if(!zip.extract("bookorbit.app",destination,m["bytes"].toInteger(),error)) return false;
    if(!validCandidate(destination,m)) {
        QFile::remove(destination); return fail(error,"Downloaded executable does not match");
    }
    if(fileTaskCancelled()) { QFile::remove(destination); return fail(error,"Cancelled"); }
    *manifest=m; return true;
}
InstallResult install(const QString &staged,const QString &destination,const QJsonObject &m) {
    auto failed=[](const QString &detail) { return InstallResult{InstallState::FailedBeforeReplace,detail}; };
    const QFileInfo target(destination), source(staged);
    if(staged==destination) return failed("install.paths: source equals destination");
    if(!safeDirectory(target.absolutePath()) || !safeDirectory(source.absolutePath())) return failed("install.paths: unsafe or missing directory");
    if(target.isSymLink() || !target.isFile()) return failed("install.destination: missing file or symlink: "+destination);
    if(source.isSymLink() || !source.isFile()) return failed("install.source: missing file or symlink");
    const auto sourceStamp = fileStamp(staged);
    if (!sourceStamp.valid) return failed("install.source: invalid executable");
    if(source.size()!=m["bytes"].toInteger()) return failed("install.size: staged executable size differs");
    if(hashFile(staged)!=m["sha256"].toString()) return failed("install.hash: staged executable checksum differs");
    if(!elf(staged)) return failed("install.abi: incompatible executable");
    // QSaveFile writes beside the installed executable and atomically replaces it.
    // Never truncate a running executable, and never retain a previous version.
    QFile input(staged); QSaveFile output(destination); output.setDirectWriteFallback(false);
    if(!input.open(QIODevice::ReadOnly)) return failed("install.open_source: "+input.errorString());
    if (fileStamp(input.handle()) != sourceStamp) return failed("install.source: executable changed");
    if(!output.open(QIODevice::WriteOnly)) return failed("install.open_destination: "+output.errorString());
    while(!input.atEnd()) {
        const auto chunk=input.read(65536);
        if(chunk.isEmpty()) return failed("install.read: "+input.errorString());
        if(output.write(chunk)!=chunk.size()) return failed("install.write: "+output.errorString());
    }
    // FAT exposes mount-defined execute bits and may reject chmod(0755).
    // Inspect the temporary file descriptor, not the still-installed pathname.
    struct stat mode{};
    if(::fstat(output.handle(),&mode)!=0) return failed("install.permissions: cannot inspect temporary file");
    if(!(mode.st_mode&S_IXUSR)) {
        if(!output.setPermissions(output.permissions()|QFileDevice::ExeOwner))
            return failed("install.permissions: "+output.errorString());
        if(::fstat(output.handle(),&mode)!=0 || !(mode.st_mode&S_IXUSR))
            return failed("install.permissions: temporary file is not executable");
    }
    if (input.error() != QFileDevice::NoError || fileStamp(input.handle()) != sourceStamp || fileStamp(staged) != sourceStamp)
        return failed("install.source: executable changed while copying");
    auto result=commit(output);
    if(result.state!=InstallState::Complete) { result.detail="install."+result.detail; return result; }
    if(::unlink(QFile::encodeName(staged))!=0) return {InstallState::InstalledCleanupPending,"install.cleanup: cannot remove staged executable"};
    return {InstallState::Complete,{}};
}
InstallResult finishInstall(const QString &staged,const QString &destination,const QJsonObject &m) {
    const QFileInfo target(destination);
    const auto stamp=fileStamp(destination);
    auto uncertain=[](const QString &detail) { return InstallResult{InstallState::ReplacedUnconfirmed,detail}; };
    if(!safeDirectory(target.absolutePath()) || target.isSymLink() || !target.isFile() ||
       target.canonicalFilePath()!=destination || target.size()!=m["bytes"].toInteger() ||
       hashFile(destination)!=m["sha256"].toString() || !elf(destination))
        return uncertain("install.confirm: installed executable does not match");
    QString error;
    if (!confirmFile(destination, &error)) return uncertain("install." + error);
    if (!stamp.valid || fileStamp(destination) != stamp)
        return uncertain("install.confirm: installed executable changed");
    if(QFileInfo::exists(staged) && ::unlink(QFile::encodeName(staged))!=0)
        return {InstallState::InstalledCleanupPending,"install.cleanup: cannot remove staged executable"};
    return {InstallState::Complete,{}};
}
}
