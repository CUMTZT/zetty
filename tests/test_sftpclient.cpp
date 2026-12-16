#include "core/SftpClient.h"

#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestSftpClient : public QObject {
    Q_OBJECT

private slots:
    void systemDirectoryListing();
};

void TestSftpClient::systemDirectoryListing()
{
    // Exercise the real QProcess and listing parser without an SSH server.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile program(dir.filePath(QStringLiteral("fake-sftp")));
    QVERIFY(program.open(QIODevice::WriteOnly));
    program.write(R"(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /home/user' ;;
    ls*) cat <<'LIST'
drwxr-xr-x    ? user  staff    64 Dec 15 21:56 /my files/.
drwxr-xr-x    ? user  staff    64 Dec 15 21:56 /my files/..
-rw-r--r--    ? user  staff    26 Dec 15 21:56 /my files/my report.txt
drwxr-xr-x    2 user  staff   128 Dec 15  2025 relative dir
lrwxr-xr-x    1 user  staff    12 Dec 15 21:57 /my files/link -> /other/target
LIST
    ;;
    *) exit 1 ;;
esac
)");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = program.fileName();
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy listed(client.get(), &SftpClient::directoryListed);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);
    client->listDirectory(QStringLiteral("/my files"));
    QTRY_COMPARE(listed.count(), 1);
    const auto entries = listed.first().at(1).value<SftpEntryList>();
    QCOMPARE(entries.size(), 3);
    QCOMPARE(entries.at(0).name, QStringLiteral("my report.txt"));
    QCOMPARE(entries.at(0).size, quint64(26));
    QCOMPARE(entries.at(1).name, QStringLiteral("relative dir"));
    QVERIFY(entries.at(1).isDirectory);
    QCOMPARE(entries.at(2).name, QStringLiteral("link"));
    QVERIFY(entries.at(2).isSymlink);
}

QTEST_GUILESS_MAIN(TestSftpClient)
#include "test_sftpclient.moc"
