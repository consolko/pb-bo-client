#pragma once

#include "i18n.h"
#include <QObject>
#include <QStringList>
#include <QVariantMap>
#include <functional>

class BookOrbitSession;
class DownloadRegistry;

// Positions stop after the current file. Verification may cancel the current
// file; it then counts as unchecked. Book totals come from the projection.
class SyncBatch : public QObject {
public:
    enum class Kind { Positions, Verification };
    enum class FileResult { Success, Different, Error, Cancelled, Stale };
    SyncBatch(const BookOrbitSession &session, const DownloadRegistry &registry);

    void start(Kind kind);
    void stopAfterCurrent();
    void cancelVerification();
    void fileFinished(FileResult result);
    bool syncing() const { return running && kind == Kind::Positions; }
    bool verifying() const { return running && kind == Kind::Verification; }
    bool active() const { return running; }
    QVariantMap status() const;

    std::function<void(Kind, QString, UiMessage)> startFile;
    std::function<void()> changed, betweenFiles;
    std::function<QVariantMap()> summary;
    std::function<void(Kind, UiMessage, bool)> completed;

private:
    void advance();
    void finish();
    bool mayContinue() const;
    UiMessage verificationReport() const;
    UiMessage syncReport(bool success) const;

    const BookOrbitSession &session;
    const DownloadRegistry &registry;
    Kind kind = Kind::Positions;
    QString profile;
    quint64 generation = 0;
    QStringList queue;
    int total = 0, processed = 0, succeeded = 0, different = 0, errors = 0;
    bool running = false, inFlight = false, stopped = false, stale = false;
};
