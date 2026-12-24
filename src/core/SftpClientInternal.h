#pragma once

#include "core/SftpClient.h"
#include "core/SftpPathUtils.h"

#include <QByteArray>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>

namespace zerminal {

namespace sftpInternal {

inline constexpr int kMaxListingEntries = 200000;
inline constexpr int kMaxListingLineBytes = 64 * 1024;
inline constexpr int kMaxSftpProcessOutputBytes = 64 * 1024 * 1024;
inline constexpr int kMaxSftpProcessErrorBytes = 1024 * 1024;

void beginPendingRemoteCleanup();
void finishPendingRemoteCleanup();

int shutdownStopWaitMs(int defaultMs);
bool batchSafe(const QString &value);
QString quoteSftpArgument(const QString &value);
QString textFromBytes(const QByteArray &bytes);
QProcessEnvironment sftpProcessEnvironment();
QString sftpFailureText(const QByteArray &stdoutData, const QByteArray &stderrData,
                        int exitCode);
QString parsePwd(const QByteArray &output);
QString remoteParentPath(const QString &path);
QString remoteBaseName(const QString &path);
QString remoteChildPath(const QString &directory, const QString &name);
bool listingFollowsToDirectory(const QByteArray &output);
QString octalPermissions(quint32 permissions);
quint32 modeFromPermissions(const QString &permissions);
quint32 parseMtime(const QString &month, const QString &day, const QString &timeOrYear);
SftpEntryList parseListing(const QByteArray &output);

SftpClient *createLibssh2SftpClient(const SftpLaunchSpec &spec,
                                    SftpPromptHandler promptHandler,
                                    QObject *parent);
SftpClient *createSystemSftpClient(const SftpLaunchSpec &spec, QObject *parent);

} // namespace sftpInternal

} // namespace zerminal
