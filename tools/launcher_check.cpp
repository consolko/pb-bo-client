#include "launcher.h"
#include "file_commit.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <sys/stat.h>

static void require(bool ok, const char *message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
    std::printf("PASS: %s\n", message);
}
static QByteArray read(const QString &path) {
    QFile file(path); require(file.open(QIODevice::ReadOnly), "read fixture"); return file.readAll();
}
static void write(const QString &path, const QByteArray &bytes) {
    QFile file(path); require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write fixture");
}
#ifdef BOOKORBIT_FSYNC_CHECK
static QString watched, order;
static int failAt = 0;
static bool replaceConfig = false;
extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd) {
    if (watched.isEmpty()) return __real_fsync(fd);
    struct stat state{};
    if (::fstat(fd, &state) != 0) return -1;
    const bool directory = S_ISDIR(state.st_mode);
    const auto path = QFileInfo("/proc/self/fd/" + QString::number(fd)).symLinkTarget();
    if ((directory ? path : QFileInfo(path).absolutePath()) != QFileInfo(watched).absolutePath()) return __real_fsync(fd);
    order += directory ? 'D' : 'F';
    if (order.size() == failAt) {
        if (!replaceConfig) { errno = EIO; return -1; }
        if (::rename(QFile::encodeName(watched + ".incoming"), QFile::encodeName(watched)) != 0) return -1;
    }
    return __real_fsync(fd);
}

static void checkDurability(const QString &root, const QByteArray &original) {
    const auto config = root + "/system/config/desktop/view.json";
    const auto backup = config + ".bookorbit-backup";
    require(QDir().mkpath(QFileInfo(config).absolutePath()), "create launcher durability fixture");
    write(config, original);
    const auto attempt = [&](int failure, bool swap = false) {
        watched = config;
        order.clear();
        failAt = failure;
        replaceConfig = swap;
        const auto error = installLauncher(root);
        watched.clear();
        return error.isEmpty();
    };
    require(!attempt(1) && order == "F" && !QFile::exists(backup) && read(config) == original,
            "backup file sync failure leaves the firmware configuration untouched");
    require(!attempt(2) && order == "FD" && read(backup) == original && read(config) == original,
            "backup directory sync failure prevents replacement of the firmware configuration");
    const auto first = fileStamp(backup);
    require(!attempt(2) && order == "FD" && fileStamp(backup) == first && read(config) == original,
            "retry must confirm the existing backup without writing a second copy");
    require(!attempt(3) && order == "FDF" && fileStamp(backup) == first && read(config) == original,
            "a file sync failure before replacement preserves the previous view");

    auto other = QJsonDocument::fromJson(original).object();
    other["newDesktopSetting"] = 42;
    const auto newer = QJsonDocument(other).toJson();
    write(config + ".incoming", newer);
    require(!attempt(3, true) && order == "FDF" && read(config) == newer && fileStamp(backup) == first,
            "a newer view published during file sync cannot be overwritten by the old registration");
    require(!attempt(4) && order == "FDFD", "directory sync failure after replacing view.json is reported");
    const auto visible = read(config);
    const auto view = QJsonDocument::fromJson(visible).object();
    const auto installed = fileStamp(config);
    require(view["newDesktopSetting"] == 42 && view["applications"].toObject()["U_bookorbit"].toObject()["title"] == "BookOrbit" &&
            fileStamp(backup) == first && read(backup) == original, "the visible replacement includes the latest settings and the first backup survives");
    require(!attempt(2) && order == "FD" && fileStamp(config) == installed && fileStamp(backup) == first,
            "an already listed icon cannot hide a failed directory confirmation");
    require(attempt(0) && order == "FD" && fileStamp(config) == installed && read(config) == visible && fileStamp(backup) == first,
            "restart confirms the visible registration without replacing either file");
}
#endif

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    require(temp.isValid(), "isolated storage");
    const QString root = temp.path(), config = root + "/system/config/desktop/view.json";
    require(!installLauncher(root).isEmpty(), "missing firmware configuration is not invented");
    require(QDir().mkpath(QFileInfo(config).absolutePath()), "create fixture directory");
    const QByteArray original = R"({"version":"7","applications":{"Other":{"title":"Other"},"U_bookorbit":{"path":"applications/bookorbit.app","visible":"0","param":["keep"],"icon":{"theme":"custom"}}},"view":{"groups":[{"title":"Custom","apps":["Other"]}]}})";
#ifdef BOOKORBIT_FSYNC_CHECK
    checkDurability(root + "/durability", original);
#endif
    write(config, original);
    const auto backup = config + ".bookorbit-backup";
    require(QFile::link(config, backup) && !installLauncher(root).isEmpty() && read(config) == original &&
            QFile::remove(backup), "a symlink cannot stand in for the first backup");
    write(backup, "broken JSON");
    require(!installLauncher(root).isEmpty() && read(config) == original && read(backup) == "broken JSON" &&
            QFile::remove(backup), "an invalid existing backup blocks registration and remains intact");
    require(installLauncher(root).isEmpty(), "register launcher");
    const auto updated = read(config);
    const auto doc = QJsonDocument::fromJson(updated).object();
    const auto old = QJsonDocument::fromJson(original).object();
    const auto apps = doc["applications"].toObject();
    const auto entry = apps["U_bookorbit"].toObject();
    const auto group = doc["view"].toObject()["groups"].toArray().first().toObject();
    require(group["title"] == "Custom" && group["apps"].toArray() == QJsonArray({"Other", "U_bookorbit"})
            && apps["Other"] == old["applications"].toObject()["Other"], "append to existing group and preserve other apps");
    write(root + "/applications/bookorbit.app", "executable fixture");
    const QString executable = entry["path"].toString();
    require(entry["title"] == "BookOrbit" && QDir::isAbsolutePath(executable) && QFileInfo::exists(executable)
            && read(executable) == "executable fixture", "launcher resolves executable independently of working directory");
    require(entry["visible"] == "0" && entry["icon"].toObject()["theme"] == "custom" &&
            entry["param"] == old["applications"].toObject()["U_bookorbit"].toObject()["param"], "preserve custom entry fields");
    require(read(config + ".bookorbit-backup") == original, "exact original backup");
    const QString normalPath = root + '/' + entry["icon"].toObject()["path"].toString();
    const QString focusedPath = root + '/' + entry["focused_icon"].toObject()["path"].toString();
    const QImage normal(normalPath), focused(focusedPath);
    require(normal.size() == QSize(120, 120) && focused.size() == normal.size(), "native icon dimensions");
    require(read(normalPath).mid(28, 2) == QByteArray::fromHex("0800"), "8-bit BMP for PocketBook");
    require(normal.pixelColor(0, 0).lightness() > 240 && focused.pixelColor(0, 0).lightness() < 15, "normal and focused states");
    require(installLauncher(root).isEmpty() && read(config) == updated && read(config + ".bookorbit-backup") == original, "repeat preserves config and backup");
    require(QFile::remove(normalPath) && installLauncher(root).isEmpty() && QFile::exists(normalPath), "restore missing icon");
    for (const auto bytes : {QByteArray("broken JSON"), QByteArray("[]"), QByteArray("{\"applications\":[]}")}) {
        write(config, bytes);
        require(!installLauncher(root).isEmpty() && read(config) == bytes, "refuse malformed config without changes");
    }
    write(config, original);
    require(QFile::remove(focusedPath) && QDir().mkdir(focusedPath), "block icon destination");
    require(!installLauncher(root).isEmpty() && read(config) == original, "icon failure preserves config");
    return 0;
}
