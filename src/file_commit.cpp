#include "file_commit.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>

static bool ioFailure(QString *error,const QString &operation) {
    if (error) *error=operation+": "+QString::fromLocal8Bit(std::strerror(errno));
    return false;
}
bool syncDirectory(const QString &path,QString *error) {
    const QFileInfo info(path);
    if (!info.isDir() || info.isSymLink() || info.canonicalFilePath()!=info.absoluteFilePath()) {
        if (error) *error="open_directory: unsafe directory";
        return false;
    }
    const int fd=::open(QFile::encodeName(path),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return ioFailure(error,"open_directory");
    const bool ok=::fsync(fd)==0;
    if (!ok) ioFailure(error,"sync_directory");
    ::close(fd); return ok;
}
FileCommitResult commitFile(QSaveFile &file, const FileStamp *expected) {
    auto failed=[](const QString &detail) { return FileCommitResult{FileCommitState::FailedBeforeReplace,detail}; };
    if (!file.flush()) return failed("flush: "+file.errorString());
    if (::fsync(file.handle())!=0) return failed("sync_file: "+QString::fromLocal8Bit(std::strerror(errno)));
    const QFileInfo target(file.fileName());
    const auto parent=target.absolutePath();
    const int dir=::open(QFile::encodeName(parent),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (dir<0) return failed("open_directory: "+QString::fromLocal8Bit(std::strerror(errno)));
    if (expected && (expected->valid ? fileStamp(file.fileName()) != *expected : target.exists() || target.isSymLink())) {
        ::close(dir);
        return failed("commit: destination changed");
    }
    if (!file.commit()) { ::close(dir); return failed("commit: "+file.errorString()); }
    const bool ok=::fsync(dir)==0;
    const QString detail=ok ? QString{} : "sync_directory: "+QString::fromLocal8Bit(std::strerror(errno));
    ::close(dir);
    return {ok ? FileCommitState::Complete : FileCommitState::ReplacedUnconfirmed,detail};
}
FileCommitResult saveDurable(const QString &path, const QByteArray &data, const FileStamp *expected) {
    const QFileInfo info(path),parent(info.absolutePath());
    if (info.isSymLink() || !parent.isDir() || parent.canonicalFilePath()!=parent.absoluteFilePath())
        return {FileCommitState::FailedBeforeReplace,"save: unsafe path"};
    QSaveFile file(path); file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data)!=data.size())
        return {FileCommitState::FailedBeforeReplace,"write: "+file.errorString()};
    return commitFile(file, expected);
}
bool confirmFile(const QString &path, QString *error) {
    const auto before = fileStamp(path);
    const auto changed = [error] {
        if (error) *error = "sync_file: unsafe or changed file";
        return false;
    };
    if (!before.valid) return changed();
    const int fd = ::open(QFile::encodeName(path), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return ioFailure(error, "open_file");
    if (fileStamp(fd) != before) {
        ::close(fd);
        return changed();
    }
    const bool synced = ::fsync(fd) == 0;
    if (!synced) ioFailure(error, "sync_file");
    const auto after = fileStamp(fd);
    ::close(fd);
    if (!synced) return false;
    if (after != before || fileStamp(path) != before) return changed();
    if (!syncDirectory(QFileInfo(path).absolutePath(), error)) return false;
    return fileStamp(path) == before || changed();
}
FileCommitResult moveDurable(const QString &source,const QString &destination) {
    if (!fileStamp(source).valid || QFileInfo::exists(destination) || QFileInfo(destination).isSymLink())
        return {FileCommitState::FailedBeforeReplace,"rename: unsafe source or existing destination"};
    if (::rename(QFile::encodeName(source),QFile::encodeName(destination))!=0)
        return {FileCommitState::FailedBeforeReplace,"rename: "+QString::fromLocal8Bit(std::strerror(errno))};
    QString error;
    const bool ok=syncDirectory(QFileInfo(destination).absolutePath(),&error) && syncDirectory(QFileInfo(source).absolutePath(),&error);
    return {ok ? FileCommitState::Complete : FileCommitState::ReplacedUnconfirmed,error};
}
bool makeDurableDirectory(const QString &path,QString *error) {
    if (!QDir().mkpath(path)) { if (error) *error="create_directory: failed"; return false; }
    // Account setup may have created ancestors before this transaction started.
    struct stat device{}; if (::stat(QFile::encodeName(path),&device)!=0) return ioFailure(error,"stat_directory");
    QString directory=path;
    while (true) {
        if (!syncDirectory(directory,error)) return false;
        const auto parent=QFileInfo(directory).absolutePath(); struct stat next{};
        if (parent==directory) break;
        if (::stat(QFile::encodeName(parent),&next)!=0) return ioFailure(error,"stat_directory");
        if (next.st_dev!=device.st_dev) break;
        directory=parent;
    }
    return true;
}

static FileStamp regularFile(const struct stat &state) {
    if (!S_ISREG(state.st_mode)) return {};
#ifdef Q_OS_MACOS
    const auto modified=state.st_mtimespec,changed=state.st_ctimespec;
#else
    const auto modified=state.st_mtim,changed=state.st_ctim;
#endif
    return {quint64(state.st_dev),quint64(state.st_ino),qint64(state.st_size),
        qint64(modified.tv_sec)*1000000000+modified.tv_nsec,
        qint64(changed.tv_sec)*1000000000+changed.tv_nsec,true};
}
FileStamp fileStamp(const QString &path) {
    const QFileInfo info(path);
    struct stat state{};
    if (path.isEmpty() || info.canonicalFilePath() != info.absoluteFilePath() ||
        ::lstat(QFile::encodeName(path), &state) != 0) return {};
    return regularFile(state);
}
FileStamp fileStamp(int descriptor) {
    struct stat state{};
    if (descriptor < 0 || ::fstat(descriptor, &state) != 0) return {};
    return regularFile(state);
}
