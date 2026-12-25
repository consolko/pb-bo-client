#include "file_executor.h"
#include "progress.h"

FileExecutor::FileExecutor() {
    worker->moveToThread(&thread);
    connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
    thread.start();
    QMetaObject::invokeMethod(worker, [this] {
        caches = std::make_unique<ProgressCacheScope>();
    }, Qt::QueuedConnection);
}

FileExecutor::~FileExecutor() {
    stop();
}

void FileExecutor::stop() {
    if (stopping) return;
    stopping = true;
    // Cancel queued work first. Cancelling the running job can immediately
    // unblock the worker and let it start the next job.
    for (auto it = tasks.rbegin(); it != tasks.rend(); ++it) {
        if (auto cancel = it->lock()) cancel->store(true);
    }
    // The final event follows all accepted jobs, including any commit that
    // must finish despite cancellation. Destroy both timers in their thread.
    QMetaObject::invokeMethod(worker, [this] { caches.reset(); }, Qt::BlockingQueuedConnection);
    thread.quit();
    thread.wait();
}
