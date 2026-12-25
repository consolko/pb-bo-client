#pragma once

#include "file_work.h"
#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <functional>

class RegistryCleanup : public QObject {
public:
    struct Context {
        QString scope;
        quint64 generation;
        QJsonObject records;
        bool ready;
        bool busy;
    };
    using Current = std::function<Context()>;
    using Diagnostic = std::function<void(const QString &, QJsonObject)>;

    RegistryCleanup(FileExecutor &files, Current current, Diagnostic diagnostic);
    ~RegistryCleanup() override;

    void run(const QString &verifiedFile = {});
    void cancel();
    void reset();
    void invalidate(const QString &id) { durable.remove(id); }
    void block(const QString &journal) { blockedTransfers.insert(journal); }
    void committed(const QString &id, const QString &file, const FileStamp &stamp);

    bool pending() const { return deferred; }
    bool running() const { return state == State::Running; }
    bool cancelled() const { return state == State::Cancelled; }
    quint64 generation() const { return sequence; }

private:
    enum class State { Idle, Running, Completed, Cancelled };
    struct Proof { FileStamp record, file; };
    struct Transfer;
    struct Candidates;

    static Candidates discover(const Context &context, const FileCancellation &cancel);
    void apply(const Context &context, const Candidates &candidates);
    void verify(const Context &context, const Transfer &transfer, const QString &selected);
    void retire(const Context &context, const Transfer &transfer);
    template<class Work, class Done> void submit(const Context &context, Work work, Done done);

    FileExecutor &files;
    Current current;
    Diagnostic log;
    FileCancellation active;
    State state = State::Idle;
    quint64 sequence = 0;
    bool deferred = false;
    bool justCommitted = false;
    QHash<QString, Proof> durable;
    QSet<QString> blockedTransfers;
};
