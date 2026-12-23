#include "core/ProcessRunner.h"

#include "core/BoundedIo.h"

#include <QCoreApplication>
#include <QObject>

#include <atomic>
#include <memory>

namespace zerminal {

namespace ProcessRunner {

namespace {

void appendRead(QByteArray *buffer, const char *chunk, int length, int maxBytes,
                BufferPolicy policy)
{
    if (!buffer || length <= 0)
        return;
    if (policy == BufferPolicy::KeepHead) {
        if (buffer->size() >= maxBytes)
            return;
        const int take = qMin(length, maxBytes - buffer->size());
        if (take > 0)
            buffer->append(chunk, take);
        return;
    }
    appendBoundedTail(buffer, QByteArray(chunk, length), maxBytes);
}

} // namespace

void drainChannel(QProcess *process, QProcess::ProcessChannel channel,
                  QByteArray *buffer, int maxBytes, BufferPolicy policy)
{
    if (!process || !buffer)
        return;
    const QProcess::ProcessChannel previous = process->readChannel();
    process->setReadChannel(channel);
    drainCurrentChannel(process, buffer, maxBytes, policy);
    process->setReadChannel(previous);
}

void drainCurrentChannel(QProcess *process, QByteArray *buffer, int maxBytes,
                         BufferPolicy policy)
{
    if (!process || !buffer)
        return;
    char chunk[8192];
    for (;;) {
        const qint64 n = process->read(chunk, sizeof(chunk));
        if (n <= 0)
            break;
        appendRead(buffer, chunk, static_cast<int>(n), maxBytes, policy);
    }
}

void retireKilledProcess(QProcess *proc, std::function<void()> cleanup)
{
    if (!proc) {
        if (cleanup)
            cleanup();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    // Keep the process independent of its owning panel so panel destruction
    // cannot block while the process is reaped.  This bounds window closing
    // only; Qt may still wait for a remaining process during application
    // teardown after the event loop has returned.
    proc->setParent(QCoreApplication::instance());
    const auto done = std::make_shared<std::atomic<bool>>(false);
    auto complete = [proc, cleanup = std::move(cleanup), done]() {
        if (!done->exchange(true) && cleanup)
            cleanup();
        proc->deleteLater();
    };
    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                     proc, [complete](int, QProcess::ExitStatus) { complete(); });
    QObject::connect(proc, &QProcess::errorOccurred, proc,
                     [complete](QProcess::ProcessError error) {
                         if (error == QProcess::FailedToStart)
                             complete();
                     });
    // A process that is still Starting must not receive its queued batch
    // once cancellation has won.  Catch the late start and kill it there.
    QObject::connect(proc, &QProcess::started, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning)
            proc->kill();
    });
    proc->kill();
}

void finishKilledProcess(QProcess *proc, int waitMs,
                         std::function<void()> cleanup)
{
    if (!proc) {
        if (cleanup)
            cleanup();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    if (proc->state() == QProcess::Starting) {
        retireKilledProcess(proc, std::move(cleanup));
        return;
    }
    proc->kill();
    if (waitMs > 0 && proc->waitForFinished(waitMs)) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    retireKilledProcess(proc, std::move(cleanup));
}

} // namespace ProcessRunner

} // namespace zerminal
