#include "i18n.h"
#include "device.h"
#include "reader_database.h"
#include "progress.h"
#include <cmath>
#include <QDesktopServices>
#include <QUrl>
#include <QFileInfo>
#include <utility>
#ifdef POCKETBOOK_DEVICE
#include <QImage>
#include <cstdlib>
#include <cstring>
#include <QLibrary>
#include <QDateTime>
#include <exception>
#include <string>
// Keep InkView macros out of Qt translation units.
#include <inkview.h>
#endif

namespace {
constexpr char readerDatabasePath[] = "/mnt/ext1/system/explorer-3/explorer-3.db";
#ifdef POCKETBOOK_DEVICE
constexpr char supportedFirmware[] = "U634.6.10.3425";
constexpr char frameworkPath[] = "/ebrmain/lib/libframework2.so";
constexpr char fb2WrapperPath[] = "/ebrmain/lib/libpbrdwrapper.so";
#endif
}

QSize setupDevice() {
#ifdef POCKETBOOK_DEVICE
    InitInkview(TASK_MAKEACTIVE | TASK_SINGLEINSTANCE);
    // NewTaskEx can bypass SINGLEINSTANCE; reuse the registered application task.
    const int current = GetCurrentTask();
    const taskinfo *self = GetTaskInfo(current);
    const QByteArray application = self && self->appname ? self->appname : "";
    int tasks[128];
    const int count = qMin(GetTaskList(tasks, 128), 128);
    for (int i = 0; i < count && !application.isEmpty(); ++i) {
        if (tasks[i] == current) continue;
        const taskinfo *info = GetTaskInfo(tasks[i]);
        if (info && info->appname && application == info->appname) {
            SetActiveTask(tasks[i], 0);
            return {}; // main exits this duplicate before opening its cache or network.
        }
    }
    return {ScreenWidth(), ScreenHeight() - PanelHeight()};
#else
    return {600, 800};
#endif
}

void showStartupScreen(const QSize &screen) {
#ifdef POCKETBOOK_DEVICE
    // Paint before Qt/QML startup; the first QML frame replaces this image.
    const double scale = screen.width() / 600.0;
    const int size = qRound(240 * scale), gap = qRound(12 * scale), textHeight = qRound(40 * scale);
    const int top = (screen.height() - size - gap - textHeight) / 2;
    const auto image = QImage(":/icons/bookorbit.png").scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_Grayscale8);
    ClearScreen();
    if (!image.isNull()) {
        if (auto *bitmap = NewBitmap8(image.width(), image.height())) {
            for (int y = 0; y < image.height(); ++y)
                std::memcpy(bitmap->data + y * bitmap->scanline, image.constScanLine(y), image.width());
            DrawBitmap((screen.width() - image.width()) / 2, top, bitmap);
            std::free(bitmap);
        }
    }
    if (auto *font = OpenFont(deviceFont().toUtf8().constData(), qRound(26 * scale), 1)) {
        SetFont(font, BLACK);
        DrawTextRect(0, top + size + gap, screen.width(), textHeight, "BookOrbit client", ALIGN_CENTER | VALIGN_MIDDLE);
        CloseFont(font);
    }
    FullUpdate();
#else
    Q_UNUSED(screen)
#endif
}

QString deviceLanguage() {
#ifdef POCKETBOOK_DEVICE
    const auto config = GetGlobalConfig();
    return config ? QString::fromUtf8(ReadString(config, "language", "en")) : QStringLiteral("en");
#else
    return QLocale::system().name();
#endif
}

QString deviceFont() {
#ifdef POCKETBOOK_DEVICE
    const char *name = iv_get_default_font(FONT_FAMILY);
    return name ? QString::fromUtf8(name) : QStringLiteral("DejaVu Sans");
#else
    return QStringLiteral("DejaVu Sans");
#endif
}

bool openReader(const QString &path) {
#ifdef POCKETBOOK_DEVICE
    // Let the firmware reuse the reader task and perform its normal book hand-off.
    // Direct NewTask creates another reader on every click, even for the same EPUB.
    QByteArray filename = path.toUtf8();
    return OpenBook(filename.constData(), nullptr, 0) > 0;
#else
    return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
#endif
}

void scanBook(const QString &path) {
#ifdef POCKETBOOK_DEVICE
    const int scanner = FindTaskByAppName("/ebrmain/bin/scanner.app");
    if (scanner <= 0) return;
    // Verified U634 scanner request; scan only the downloaded book's directory.
    QByteArray request = ("-scan:"+QFileInfo(path).absolutePath()).toUtf8();
    SendRequestTo(scanner, REQ_OPENBOOK, request.data(), request.size()+1, 0, 1000);
#else
    Q_UNUSED(path)
#endif
}

bool readerBookIndexed(const QString &path) {
#ifdef POCKETBOOK_DEVICE
    return ReaderDatabase(readerDatabasePath).indexed(path);
#else
    Q_UNUSED(path)
    return true;
#endif
}

ReaderFileState readerFileState(const QString &path) {
#ifdef POCKETBOOK_DEVICE
    const QByteArray target = path.toUtf8();
    int foundTask = -1, foundSubtask = -1;
    const int found = FindTaskByBook(target.constData(), &foundTask, &foundSubtask);
    if (found < 0) return ReaderFileState::Unknown;
    int tasks[128];
    const int count = GetTaskList(tasks, 128);
    if (count < 0 || count >= 128) return ReaderFileState::Unknown;
    QStringList openBooks;
    for (int i = 0; i < count; ++i) {
        const taskinfo *info = GetTaskInfo(tasks[i]);
        if (!info) return ReaderFileState::Unknown;
        for (int j = 0; j < info->nsubtasks; ++j) {
            const char *book = info->subtasks[j].book;
            if (book && *book) openBooks.append(QString::fromUtf8(book));
        }
    }
    const auto profile = readerProfile();
    const auto state = resolveReaderFileState(readerDatabasePath, profile, path, std::move(openBooks), found);
    return readerProfile() == profile ? state : ReaderFileState::Unknown;
#else
    Q_UNUSED(path)
    return ReaderFileState::Closed;
#endif
}

// Request the firmware's normal connection flow; do not toggle hardware or hold Wi-Fi awake.
bool connectNetwork() {
#ifdef POCKETBOOK_DEVICE
    const auto *info = NetInfo();
    if (info && info->connected) return true;
    return NetConnect(nullptr) == NET_OK;
#else
    return true;
#endif
}

bool networkConnected() {
#ifdef POCKETBOOK_DEVICE
    const auto *info=NetInfo(); return info && info->connected;
#else
    return true;
#endif
}
UiMessage updateDeviceError(QJsonObject *details) {
#ifdef POCKETBOOK_DEVICE
    const QString firmware=QString::fromLatin1(GetSoftwareVersion());
    const bool usb=IsUSBconnected(), charging=IsCharging();
    const int power=GetBatteryPower();
    if(details) *details={{"firmware",firmware},{"usb",usb},{"battery",power},{"charging",charging},{"connected",networkConnected()}};
    if(firmware!=supportedFirmware) return uiMessage("updates_are_unavailable_for_this_firmware");
    // Until mass-storage mode is independently identified, conservatively block any USB connection.
    if(usb) return uiMessage("disconnect_usb_before_installing_the_update");
    if(!charging && (power<30 || power>100)) return uiMessage("charge_the_battery_to_at_least_30_before_updating");
#else
    if(details) *details={{"firmware","desktop"},{"connected",networkConnected()}};
    return uiMessage("updates_can_only_be_installed_on_pocketbook_pb634");
#endif
    return {};
}

QString readerProfile() {
#ifdef POCKETBOOK_DEVICE
    const char *profile = GetCurrentProfile();
    return profile ? QString::fromUtf8(profile) : QStringLiteral("");
#else
    return {};
#endif
}

std::function<ReaderRecents(const FileCancellation &)> readerRecentsTask(const QStringList &paths,const QString &profile) {
    return [paths,profile](const FileCancellation &cancel) {
        return readReaderRecents(readerDatabasePath,paths,profile,cancel);
    };
}
ReaderRecents readerRecents(const QStringList &paths) {
    const auto profile=readerProfile();
    auto result=readerRecentsTask(paths,profile)({});
    if (readerProfile()!=profile) { result.available=false; result.files.clear(); }
    return result;
}

bool readerPosition(const QString &path, QString *position, bool *completed) {
#ifdef POCKETBOOK_DEVICE
    if (path.endsWith(".fb2", Qt::CaseInsensitive) && QByteArray(GetSoftwareVersion()) != supportedFirmware) return false;
    const auto profile = readerProfile();
    const auto saved = ReaderDatabase(readerDatabasePath).position(path, profile);
    if (!saved || readerProfile() != profile) return false;
    *position = saved->value;
    if (completed) *completed = saved->completed;
    return true;
#else
    Q_UNUSED(path) Q_UNUSED(position) Q_UNUSED(completed)
    return false;
#endif
}

#ifdef POCKETBOOK_DEVICE
namespace {
UiMessage checkAllBooksClosed() {
    const auto unknown = uiMessage("could_not_check_the_reader_state_positions_were_kept_unchanged_try_again");
    int tasks[128];
    const int count = GetTaskList(tasks, 128);
    if (count < 0 || count >= 128) return unknown;
    for (int i = 0; i < count; ++i) {
        const auto *info = GetTaskInfo(tasks[i]);
        if (!info) return unknown;
        for (int j = 0; j < info->nsubtasks; ++j)
            if (info->subtasks[j].book && *info->subtasks[j].book)
                return uiMessage("close_all_books_in_the_built_in_reader_and_retry_sync");
    }
    return {};
}
}
#endif

UiMessage saveReaderPosition(const QString &path, const QString &expectedPosition,
                             const PreparedReaderPosition &prepared, const QString &profile) {
#ifdef POCKETBOOK_DEVICE
    // Private Cloud ABI verified only on this firmware. The SQLite snapshots are read-only.
    if (QByteArray(GetSoftwareVersion()) != supportedFirmware)
        return uiMessage("native_position_saving_is_unavailable_for_this_firmware");
    if (!prepared.coordinate || prepared.native.isEmpty()) return uiMessage("the_position_does_not_match_this_book");
    const double percentage = prepared.percentage;
    if (!prepared.estimate || !std::isfinite(percentage) || percentage < 0 || percentage > 100)
        return uiMessage("the_position_was_recognized_but_the_book_percentage_could_not_be_b70578");
    const auto librariesMatch = [&] {
        if (!prepared.framework.valid || fileStamp(QFileInfo(frameworkPath).canonicalFilePath()) != prepared.framework)
            return false;
        if (path.endsWith(".fb2", Qt::CaseInsensitive) && !prepared.fb2.valid) return false;
        return !prepared.fb2.valid || fileStamp(QFileInfo(fb2WrapperPath).canonicalFilePath()) == prepared.fb2;
    };
    if (!librariesMatch()) return uiMessage("native_position_saving_is_unavailable_for_this_firmware");
    if (!prepared.file.valid || fileStamp(path) != prepared.file)
        return uiMessage("the_file_profile_or_account_changed_retry_the_operation");
    static QLibrary native(frameworkPath);
    native.setLoadHints(QLibrary::PreventUnloadHint);
    const auto instance = reinterpret_cast<void *(*)()>(native.resolve("_ZN10pocketbook2db9DbManager8InstanceEv"));
    const auto initProfile = reinterpret_cast<void (*)(void *)>(native.resolve("_ZN10pocketbook2db9DbManager11InitProfileEv"));
    const auto setPosition = reinterpret_cast<int (*)(void *, long long, const std::string &, int, long)>(native.resolve(
        "_ZN10pocketbook2db9DbManager11SetPositionExRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEil"));
    if (!instance || !initProfile || !setPosition)
        return uiMessage("native_position_saving_is_unavailable_for_this_firmware");
    const auto state = readerFileState(path);
    if (state == ReaderFileState::Unknown)
        return uiMessage("could_not_check_the_reader_state_positions_were_kept_unchanged_try_again");
    if (state == ReaderFileState::Open) return uiMessage("close_all_books_in_the_built_in_reader_and_retry_sync");
    if (const auto error = checkAllBooksClosed(); !error.isEmpty()) return error;
    const auto before = ReaderDatabase(readerDatabasePath).position(path, profile);
    if (!before || before->value != expectedPosition || readerProfile() != profile)
        return uiMessage("the_reader_position_or_profile_has_changed_retry_sync");
    try {
        void *db = instance();
        if (!db) return uiMessage("could_not_confirm_that_the_position_was_saved_retry_sync");
        initProfile(db);
        // Release the snapshot before rechecking InkView and calling the native setter.
        const auto current = ReaderDatabase(readerDatabasePath).position(path, profile);
        if (!current || current->bookId != before->bookId || current->value != expectedPosition || readerProfile() != profile)
            return uiMessage("the_reader_position_or_profile_has_changed_retry_sync");
        if (fileStamp(path) != prepared.file) return uiMessage("the_file_profile_or_account_changed_retry_the_operation");
        if (!librariesMatch()) return uiMessage("native_position_saving_is_unavailable_for_this_firmware");
        if (const auto error = checkAllBooksClosed(); !error.isEmpty()) return error;
        const auto timestamp = readerTimestamp<long>(QDateTime::currentSecsSinceEpoch());
        if (!timestamp) return uiMessage("native_position_saving_is_unavailable_for_this_firmware");
        // The native setter owns the temporary percentage/100 counters. Only the exact position is confirmed.
        if (setPosition(db, before->bookId, prepared.native.toStdString(), qRound(percentage), *timestamp) != 0)
            return uiMessage("could_not_confirm_that_the_position_was_saved_retry_sync");
    } catch (const std::exception &) {
        return uiMessage("could_not_confirm_that_the_position_was_saved_retry_sync");
    }
    const auto after = ReaderDatabase(readerDatabasePath).position(path, profile);
    if (!after || after->bookId != before->bookId || after->value != prepared.native ||
        readerProfile() != profile || !checkAllBooksClosed().isEmpty())
        return uiMessage("could_not_confirm_that_the_position_was_saved_retry_sync");
    return {};
#else
    Q_UNUSED(path) Q_UNUSED(expectedPosition) Q_UNUSED(prepared) Q_UNUSED(profile)
    return uiMessage("native_position_saving_is_unavailable_for_this_firmware");
#endif
}
