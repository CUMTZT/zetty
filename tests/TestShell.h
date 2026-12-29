#pragma once

#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <QCoreApplication>
inline QString testShellFixture()
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/test_shell_fixture.exe");
}
#endif

inline QString testShell()
{
#ifdef Q_OS_WIN
    return QStandardPaths::findExecutable(QStringLiteral("cmd.exe"));
#else
    return QStringLiteral("/bin/sh");
#endif
}
