#include "file_work.h"
#include "progress.h"
#include "i18n.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QHash>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <QDir>
#include <QSaveFile>

QByteArray digestFile(const QString &path,const FileCancellation &cancel) {
    const auto before=fileStamp(path);
    QFile file(path); QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!before.valid || !file.open(QIODevice::ReadOnly) || fileStamp(file.handle()) != before) return {};
    while (!file.atEnd()) {
        if (fileCancelled(cancel)) return {};
        const auto bytes=file.read(65536);
        if (bytes.isEmpty()) return {};
        hash.addData(bytes);
    }
    if (fileCancelled(cancel) || file.error() != QFileDevice::NoError || fileStamp(file.handle()) != before ||
        fileStamp(path) != before) return {};
    return hash.result().toHex();
}
// shortcut: vfat keeps mtime to 2 s, so a same-size rewrite within 2 s of a check is not seen; explicit library verification always rereads.
QByteArray cachedDigest(const QString &path,const FileCancellation &cancel,bool refresh) {
    thread_local QHash<QString,std::pair<FileStamp,QByteArray>> cache;
    if (refresh) cache.remove(path);
    const auto stamp=fileStamp(path);
    if (!stamp.valid) return {};
    if (const auto it=cache.constFind(path); it!=cache.constEnd() && it->first==stamp) return it->second;
    const auto digest=digestFile(path,cancel);
    if (!digest.isEmpty() && fileStamp(path)==stamp) {
        if (cache.size()>4096) cache.clear();
        cache.insert(path,{stamp,digest});
    }
    return digest;
}

// Check the last revision's structural anchors, including PDF 1.5+ cross-reference
// streams. A bounded check cannot guarantee rendering, so a changed PDF also
// retains a recovery copy in the download record.
static bool validPdf(QFile &file, const QByteArray &head, const FileCancellation &cancel) {
    static const QRegularExpression header(R"(\A%PDF-(?:1\.[0-7]|2\.0)[ \t]*[\r\n])");
    if (!header.match(QString::fromLatin1(head)).hasMatch()) return false;

    constexpr qint64 window = 64 * 1024;
    const auto size = file.size();
    const auto tailSize = qMin(size, window);
    if (tailSize <= 0 || !file.seek(size - tailSize)) return false;
    const auto tail = QString::fromLatin1(file.read(tailSize));
    if (tail.size() != tailSize || fileCancelled(cancel)) return false;
    static const QRegularExpression footer(R"(\bstartxref\s+([0-9]{1,12})\s+%%EOF\s*\z)");
    const auto end = footer.match(tail);
    if (!end.hasMatch()) return false;
    const auto offset = end.captured(1).toLongLong();
    const auto length = size - tailSize + end.capturedStart() - offset;
    if (offset < 9 || length <= 0 || !file.seek(offset)) return false;
    const auto chunk = qMin(length, window);
    const auto index = QString::fromLatin1(file.read(chunk));
    if (index.size() != chunk || file.error() != QFileDevice::NoError || fileCancelled(cancel)) return false;

    QString dictionary;
    if (index.startsWith("xref")) {
        static const QRegularExpression table(R"(\Axref\s+\d+\s+[1-9]\d*\s+\d{10}\s+\d{5}\s+[nf]\b)");
        if (!table.match(index).hasMatch()) return false;
        const auto trailer = tail.lastIndexOf("trailer", end.capturedStart());
        if (trailer < 0 || size - tailSize + trailer <= offset) return false;
        dictionary = tail.mid(trailer + 7, end.capturedStart() - trailer - 7).trimmed();
    } else {
        static const QRegularExpression object(R"(\A[1-9]\d*\s+\d+\s+obj\s*)");
        static const QRegularExpression type(R"(/Type\s*/XRef\b)");
        static const QRegularExpression widths(R"(/W\s*\[\s*\d+\s+\d+\s+\d+\s*\])");
        static const QRegularExpression bytes(R"(/Length\s+[1-9]\d*\b)");
        static const QRegularExpression close(R"(endstream\s+endobj\s*\z)");
        const auto start = object.match(index);
        const auto stream = index.indexOf("stream");
        if (!start.hasMatch() || stream <= start.capturedEnd() ||
            !close.match(tail.left(end.capturedStart())).hasMatch()) return false;
        dictionary = index.mid(start.capturedEnd(), stream - start.capturedEnd()).trimmed();
        if (!type.match(dictionary).hasMatch() || !widths.match(dictionary).hasMatch() ||
            !bytes.match(dictionary).hasMatch()) return false;
    }
    static const QRegularExpression count(R"(/Size\s+[1-9]\d*\b)");
    static const QRegularExpression root(R"(/(?:Root\s+[1-9]\d*\s+\d+\s+R|Prev\s+\d+)\b)");
    return dictionary.startsWith("<<") && dictionary.endsWith(">>") &&
           count.match(dictionary).hasMatch() && root.match(dictionary).hasMatch();
}

bool validContent(const QString &path,const QString &format,const FileCancellation &cancel) {
    if (fileCancelled(cancel)) return false;
    if (format=="epub" || format=="kepub") return validEpub(path) && !fileCancelled(cancel);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto head=file.peek(1024);
    if (format=="docx" || format=="cbz") return head.startsWith(QByteArray("PK\003\004",4));
    if (format=="pdf") return validPdf(file, head, cancel);
    if (format=="djvu") return head.startsWith("AT&TFORM");
    if (format=="fb2") {
        QXmlStreamReader xml(&file);
        if (!xml.readNextStartElement() || xml.name()!=QStringLiteral("FictionBook")) return false;
        while (!xml.atEnd() && !fileCancelled(cancel)) xml.readNext();
        return !fileCancelled(cancel) && !xml.hasError();
    }
    return !head.isEmpty();
}
FileStamp fb2Calibration(const FileCancellation &cancel) {
#ifdef POCKETBOOK_DEVICE
    const QString path=QFileInfo("/ebrmain/lib/libpbrdwrapper.so").canonicalFilePath();
    const auto before=fileStamp(path);
    return cachedDigest(path,cancel)=="ab547f547a9e80338434c3c072dd7b560254a3d7f5a74a9adc58c89f0900b965" &&
        fileStamp(path)==before ? before : FileStamp{};
#else
    Q_UNUSED(cancel)
    FileStamp result; result.valid=true; return result;
#endif
}
PreparedReaderPosition prepareReaderPosition(const QString &path,const QString &cfi,const FileCancellation &cancel,const std::shared_ptr<const Fb2Index> &fb) {
    PreparedReaderPosition result; result.cfi=cfi; result.file=fileStamp(path);
    if (fileCancelled(cancel)) return result;
    PositionInfo resolved;
    result.coordinate=bookPosition(path,cfi,nullptr,nullptr,nullptr,&result.native,&resolved,fb);
    if (result.coordinate && !fileCancelled(cancel)) result.estimate=positionEstimate(path,resolved,&result.percentage);
#ifdef POCKETBOOK_DEVICE
    const QString framework=QFileInfo("/ebrmain/lib/libframework2.so").canonicalFilePath();
    const auto before=fileStamp(framework);
    if (cachedDigest(framework,cancel)=="69de9e57ddb9d96f6d38e54150a120efd061dbe524f8d430f90ff5b39a10c5f9" &&
        fileStamp(framework)==before) result.framework=before;
#else
    result.framework.valid=true;
#endif
    if (path.endsWith(".fb2",Qt::CaseInsensitive)) result.fb2=fb2Calibration(cancel);
    if (fileCancelled(cancel) || fileStamp(path)!=result.file) result.coordinate=result.estimate=false;
    return result;
}

QJsonObject readObject(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maxJson) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}
bool writeObject(const QString &path, const QJsonObject &object, UiMessage *error) {
    const QString directory = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(directory)) {
        if (error) *error = uiMessage("storage_create_folder").arg(directory);
        return false;
    }
    QSaveFile file(path);
    const auto bytes = QJsonDocument(object).toJson();
    if (bytes.size() > maxJson) { if (error) *error = uiMessage("storage_file_too_large"); return false; }
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (error) *error = uiMessage("storage_write_failed").arg(path).arg(int(file.error()));
        return false;
    }
    return true;
}
bool positiveId(const QJsonValue &value) {
    return value.isDouble() && value.toDouble() > 0 &&
           value.toDouble() <= 2147483647 && value.toDouble() == value.toInt();
}
