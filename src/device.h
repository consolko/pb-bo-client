#pragma once
#include <QString>
#include <QJsonObject>
#include <QSize>
#include <QMap>
#include <QStringList>
#include "file_work.h"
#include "i18n.h"
#include <functional>
#include <limits>
#include <optional>

struct ReaderRecent { qint64 bookId=0, openTime=0; };
struct ReaderRecents { QString profile; bool available=false; QMap<QString,ReaderRecent> files; };
ReaderRecents readerRecents(const QStringList &paths);
std::function<ReaderRecents(const FileCancellation &)> readerRecentsTask(const QStringList &paths,const QString &profile);
ReaderRecents readReaderRecents(const QString &database,const QStringList &paths,const QString &profile,
                              const FileCancellation &cancel={},int *batches=nullptr);

QSize setupDevice();
void showStartupScreen(const QSize &screen);
QString deviceFont();
QString deviceLanguage();
bool openReader(const QString &path);
void scanBook(const QString &path);
bool readerBookIndexed(const QString &path);
enum class ReaderFileState { Closed, Open, Unknown };
ReaderFileState readerFileState(const QString &path);

bool connectNetwork();
bool networkConnected();
UiMessage updateDeviceError(QJsonObject *details=nullptr);
bool readerPosition(const QString &path, QString *position, bool *completed=nullptr);
QString readerProfile();
// The native setter takes a signed long, which is 32 bits on the supported reader.
template<typename NativeLong>
constexpr std::optional<NativeLong> readerTimestamp(qint64 seconds) {
    static_assert(std::numeric_limits<NativeLong>::is_signed && std::numeric_limits<NativeLong>::is_integer);
    if (seconds < std::numeric_limits<NativeLong>::min() || seconds > std::numeric_limits<NativeLong>::max()) return {};
    return static_cast<NativeLong>(seconds);
}

// Empty only after the native position has been read back and confirmed.
[[nodiscard]] UiMessage saveReaderPosition(const QString &path, const QString &expectedPosition,
                                         const PreparedReaderPosition &prepared, const QString &profile);
