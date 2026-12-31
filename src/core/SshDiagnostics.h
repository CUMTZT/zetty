#pragma once

#include <QMetaType>
#include <QString>
#include <QVector>
#include <QCoreApplication>

namespace zetty {

enum class SshConnectionStage {
    None,
    LocalConfig,
    Resolve,
    Tcp,
    Proxy,
    Handshake,
    HostKey,
    Authentication,
    Tunnel,
    Shell,
    Ready,
};

enum class SshConnectionState {
    Pending,
    Running,
    Succeeded,
    Failed,
    Skipped,
};

struct SshConnectionDiagnostic {
    int hopIndex = 0;
    bool isTarget = false;
    QString name;
    QString host;
    QString user;
    int port = 22;
    SshConnectionStage stage = SshConnectionStage::None;
    SshConnectionState state = SshConnectionState::Pending;
    QString detail;
};

using SshConnectionDiagnosticList = QVector<SshConnectionDiagnostic>;

inline QString sshConnectionStageText(SshConnectionStage stage)
{
    switch (stage) {
    case SshConnectionStage::LocalConfig:
        return QCoreApplication::translate("zetty", "本地配置/密钥");
    case SshConnectionStage::Resolve:
        return QCoreApplication::translate("zetty", "解析主机");
    case SshConnectionStage::Tcp:
        return QCoreApplication::translate("zetty", "建立 TCP 连接");
    case SshConnectionStage::Proxy:
        return QCoreApplication::translate("zetty", "通过代理连接");
    case SshConnectionStage::Handshake:
        return QCoreApplication::translate("zetty", "SSH 握手");
    case SshConnectionStage::HostKey:
        return QCoreApplication::translate("zetty", "主机密钥校验");
    case SshConnectionStage::Authentication:
        return QCoreApplication::translate("zetty", "身份认证");
    case SshConnectionStage::Tunnel:
        return QCoreApplication::translate("zetty", "建立跳板转发");
    case SshConnectionStage::Shell:
        return QCoreApplication::translate("zetty", "打开终端/执行命令");
    case SshConnectionStage::Ready:
        return QCoreApplication::translate("zetty", "连接就绪");
    case SshConnectionStage::None:
        break;
    }
    return QCoreApplication::translate("zetty", "未知阶段");
}

inline QString sshConnectionStateText(SshConnectionState state)
{
    switch (state) {
    case SshConnectionState::Running:
        return QCoreApplication::translate("zetty", "进行中");
    case SshConnectionState::Succeeded:
        return QCoreApplication::translate("zetty", "成功");
    case SshConnectionState::Failed:
        return QCoreApplication::translate("zetty", "失败");
    case SshConnectionState::Skipped:
        return QCoreApplication::translate("zetty", "未测试");
    case SshConnectionState::Pending:
        break;
    }
    return QCoreApplication::translate("zetty", "等待中");
}

inline QString sshConnectionEndpointText(const SshConnectionDiagnostic &diagnostic)
{
    QString text = diagnostic.user.isEmpty()
        ? diagnostic.host
        : diagnostic.user + QLatin1Char('@') + diagnostic.host;
    if (diagnostic.port != 22)
        text += QLatin1Char(':') + QString::number(diagnostic.port);
    return text;
}

inline QString sshConnectionDiagnosticTitle(const SshConnectionDiagnostic &diagnostic)
{
    if (diagnostic.isTarget) {
        return diagnostic.name.isEmpty()
            ? QCoreApplication::translate("zetty", "目标主机")
            : QCoreApplication::translate("zetty", "目标主机 · %1").arg(diagnostic.name);
    }
    return diagnostic.name.isEmpty()
        ? QCoreApplication::translate("zetty", "跳板机 %1").arg(diagnostic.hopIndex + 1)
        : QCoreApplication::translate("zetty", "跳板机 %1 · %2").arg(diagnostic.hopIndex + 1).arg(diagnostic.name);
}

inline QString sshConnectionDiagnosticLine(const SshConnectionDiagnostic &diagnostic)
{
    QString line = sshConnectionDiagnosticTitle(diagnostic)
        + QStringLiteral("（%1）：%2").arg(sshConnectionEndpointText(diagnostic),
                                         sshConnectionStateText(diagnostic.state));
    if (diagnostic.stage != SshConnectionStage::None) {
        line += QStringLiteral(" · ") + sshConnectionStageText(diagnostic.stage);
    }
    if (!diagnostic.detail.isEmpty())
        line += QStringLiteral(" — ") + diagnostic.detail.trimmed();
    return line;
}

} // namespace zetty

Q_DECLARE_METATYPE(zetty::SshConnectionDiagnostic)
