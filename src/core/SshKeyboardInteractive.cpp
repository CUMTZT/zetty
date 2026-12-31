#include "core/SshKeyboardInteractive.h"

#include "core/SecureMemory.h"

#include <QByteArray>
#include <QCoreApplication>

namespace zetty {

SshKeyboardInteractiveResult collectKeyboardInteractiveResponses(
    const SshKeyboardInteractiveRound &round,
    const SshPromptRequest &baseRequest,
    const std::function<SshPromptResponse(const SshPromptRequest &)> &handler,
    int maxPrompts,
    int maxResponseBytes)
{
    SshKeyboardInteractiveResult result;
    const int promptCount = round.prompts.size();
    if (promptCount < 1 || promptCount > maxPrompts) {
        result.accepted = false;
        result.error = QCoreApplication::translate("zetty", "服务器请求的键盘交互验证项目数量无效（%1 项）")
                           .arg(promptCount);
        return result;
    }
    if (!handler) {
        result.accepted = false;
        result.error = QCoreApplication::translate("zetty", "缺少键盘交互验证处理器");
        return result;
    }

    result.responses.reserve(promptCount);
    for (int i = 0; i < promptCount; ++i) {
        const SshKeyboardInteractivePrompt &prompt = round.prompts.at(i);
        SshPromptRequest request = baseRequest;
        request.type = SshPromptRequest::Type::KeyboardInteractive;
        request.promptText = prompt.text;
        request.echo = prompt.echo;
        request.instruction = round.instruction;
        request.promptIndex = i;
        request.promptCount = promptCount;

        SshPromptResponse response = handler(request);
        StringCleanser responseCleanser(&response.secret);
        if (!response.accepted) {
            result.accepted = false;
            result.error = QCoreApplication::translate("zetty", "用户取消键盘交互验证");
            for (QString &secret : result.responses)
                cleanseString(&secret);
            result.responses.clear();
            return result;
        }
        QByteArray bytes = response.secret.toUtf8();
        ByteArrayCleanser bytesCleanser(&bytes);
        if (maxResponseBytes > 0 && bytes.size() > maxResponseBytes) {
            result.accepted = false;
            result.error = QCoreApplication::translate("zetty", "键盘交互验证响应过长（最多 %1 字节）")
                               .arg(maxResponseBytes);
            for (QString &secret : result.responses)
                cleanseString(&secret);
            result.responses.clear();
            return result;
        }
        result.responses.append(response.secret);
    }
    return result;
}

} // namespace zetty
