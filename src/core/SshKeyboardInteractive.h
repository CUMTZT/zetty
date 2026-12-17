#pragma once

#include "core/SshPrompt.h"

#include <QStringList>
#include <QVector>

#include <functional>

namespace zerminal {

struct SshKeyboardInteractivePrompt {
    QString text;
    bool echo = false;
};

struct SshKeyboardInteractiveRound {
    QString instruction;
    QVector<SshKeyboardInteractivePrompt> prompts;
};

struct SshKeyboardInteractiveResult {
    bool accepted = true;
    QString error;
    QStringList responses;
};

/// Collects one response per keyboard-interactive challenge in a single
/// server round.  The prompt handler is called once per challenge with the
/// same identity fields and the correct promptIndex/promptCount.
SshKeyboardInteractiveResult collectKeyboardInteractiveResponses(
    const SshKeyboardInteractiveRound &round,
    const SshPromptRequest &baseRequest,
    const std::function<SshPromptResponse(const SshPromptRequest &)> &handler,
    int maxPrompts = 8,
    int maxResponseBytes = 4096);

} // namespace zerminal
