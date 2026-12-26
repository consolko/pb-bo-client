#pragma once
#include "file_executor.h"
#include "file_commit.h"
class QJsonObject;
class QJsonValue;
struct UiMessage;
struct Fb2Index;

QByteArray digestFile(const QString &path,const FileCancellation &cancel={});
QByteArray cachedDigest(const QString &path,const FileCancellation &cancel={},bool refresh=false);
bool validContent(const QString &path,const QString &format,const FileCancellation &cancel={});
FileStamp fb2Calibration(const FileCancellation &cancel={});
struct PreparedReaderPosition {
    QString cfi,native;
    double percentage=-1;
    FileStamp file,framework,fb2;
    bool coordinate=false,estimate=false;
};
PreparedReaderPosition prepareReaderPosition(const QString &path,const QString &cfi,const FileCancellation &cancel={},const std::shared_ptr<const Fb2Index> &fb={});

constexpr qint64 maxJson=2*1024*1024;
QJsonObject readObject(const QString &path);
bool writeObject(const QString &path,const QJsonObject &object,UiMessage *error=nullptr);
bool positiveId(const QJsonValue &value);
