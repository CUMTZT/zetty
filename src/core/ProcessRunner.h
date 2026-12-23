#pragma once

#include <QByteArray>
#include <QProcess>

#include <functional>

namespace zerminal {

/// Shared helpers for bounded QProcess output draining and cancellation-safe
/// process teardown.  Previously duplicated across the SFTP, SSH tester,
/// tunnel, and ssh -G resolver implementations.
namespace ProcessRunner {

enum class BufferPolicy {
    KeepHead,
    KeepTail,
};

void drainChannel(QProcess *process, QProcess::ProcessChannel channel,
                  QByteArray *buffer, int maxBytes,
                  BufferPolicy policy = BufferPolicy::KeepTail);
void drainCurrentChannel(QProcess *process, QByteArray *buffer, int maxBytes,
                         BufferPolicy policy = BufferPolicy::KeepTail);
void retireKilledProcess(QProcess *proc, std::function<void()> cleanup = {});
void finishKilledProcess(QProcess *proc, int waitMs,
                         std::function<void()> cleanup = {});

} // namespace ProcessRunner

} // namespace zerminal
