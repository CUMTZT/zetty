#include "PrivateFileCheck.h"
#include "core/ConfigStore.h"
#include "core/I18n.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

using namespace zetty;

class TestConfigStore : public QObject {
    Q_OBJECT

private slots:
    void defaultsOnFirstRun();
    void roundTrip();
    void normalizeInvalidEntries();
    void sftpBookmarksNormalized();
    void recentProfilesAreTracked();
    void corruptFileReportsError();
    void loadSurfacesWarnings();
    void loadCapsWarningsAndCountsOmitted();
    void invalidRootReportsError();
    void saveIsPrivate();
    void configDirEnvironment();
    void cursorStyleStrings();
    void normalizedBackendAndAuth();
    void hostGroupNormalization();
    void terminalClipboardDefaultsAndMigration();
    void savedSessionRoundTrip();
    void savedSessionRemoteDirectoryValidated();
    void savedSessionPrunedAgainstProfiles();
    void tunnelRoundTripAndNormalization();
    void socksAuthRoundTripAndNormalization();
    void proxyRoundTripAndNormalization();
    void reconnectSettingsAreClamped();
    void windowHostTreeSettingsPersistAndValidate();
    void vaultSettingsPersistAndClamp();
    void credentialIdentitiesPersistAndPruneDangling();
    void i18nLanguageNormalizationAndPersistence();
};

void TestConfigStore::defaultsOnFirstRun()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    data.appearance.fontSize = 1;
    QString error;
    bool firstRun = false;
    QVERIFY(ConfigStore::load(dir.path(), &data, &error, &firstRun));
    QVERIFY(firstRun);
    QVERIFY(error.isEmpty());
    QCOMPARE(data.appearance.themeId, QStringLiteral("tabby-dark"));
    QCOMPARE(data.appearance.fontFamily, QStringLiteral("JetBrains Mono"));
    QVERIFY(data.appearance.fontSize > 1);
    QCOMPARE(data.appearance.cursorStyle, CursorStyle::Block);
    QVERIFY(data.appearance.showStatusBar);
    QVERIFY(!data.terminal.copyOnSelect);
    QVERIFY(!data.terminal.rightClickPaste);
    QVERIFY(data.terminal.stickyCommandHeader);
    QVERIFY(!data.terminal.allowOsc52Clipboard);
    QCOMPARE(data.sftp.sortField, SftpSortField::Name);
    QVERIFY(data.sftp.sortAscending);
    QVERIFY(data.sftp.directoriesFirst);
    QCOMPARE(data.sftp.searchMaxDirectories, 2000);
    QCOMPARE(data.sftp.searchMaxEntries, 100000);
    QCOMPARE(data.sftp.searchMaxResults, 2000);
    QVERIFY(data.session.autoReconnectOnDisconnect);
    QCOMPARE(data.session.reconnectAttempts, 3);
    QCOMPARE(data.session.reconnectInterval, 2);
    QVERIFY(data.profiles.isEmpty());
    QVERIFY(data.jumpHosts.isEmpty());
    QVERIFY(!data.window.hostTreeOpen);
    QCOMPARE(data.window.hostTreeWidth, kHostTreeWidthDefault);
    QVERIFY(data.window.collapsedProfileGroups.isEmpty());
    QVERIFY(!QFile::exists(ConfigStore::configFilePath(dir.path())));
}

void TestConfigStore::roundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    data.appearance.themeId = QStringLiteral("one-dark");
    data.appearance.fontFamily = QStringLiteral("DejaVu Sans Mono");
    data.appearance.fontSize = 17;
    data.appearance.lineHeight = 1.4;
    data.appearance.cursorStyle = CursorStyle::Bar;
    data.appearance.cursorBlink = false;
    data.appearance.showStatusBar = false;
    data.terminal.shell = QStringLiteral("/bin/zsh");
    data.terminal.workingDirectory = QStringLiteral("~/work");
    data.terminal.scrollbackLines = 9000;
    data.terminal.copyOnSelect = true;
    data.terminal.rightClickPaste = false;
    data.terminal.stickyCommandHeader = false;
    data.terminal.allowOsc52Clipboard = true;
    data.sftp.sortField = SftpSortField::Modified;
    data.sftp.sortAscending = false;
    data.sftp.directoriesFirst = false;
    data.sftp.searchMaxDirectories = 42;
    data.sftp.searchMaxEntries = 4200;
    data.sftp.searchMaxResults = 84;
    data.sftp.bookmarks = QStringList{QStringLiteral("/srv/data"), QStringLiteral("/var/log")};
    data.ssh.connectTimeout = 25;
    data.ssh.keepAlive = false;
    data.session.restoreOnStartup = false;
    data.session.autoReconnectSsh = false;
    data.session.autoReconnectOnDisconnect = false;
    data.session.reconnectAttempts = 5;
    data.session.reconnectInterval = 7;
    data.window.hasGeometry = true;
    data.window.x = 120;
    data.window.y = 80;
    data.window.width = 1500;
    data.window.height = 900;
    data.window.maximized = true;
    data.window.hostTreeOpen = true;
    data.window.hostTreeWidth = 320;
    data.window.collapsedProfileGroups = QStringList{
        QStringLiteral("Prod/Region"), QStringLiteral("公司/生产")};

    JumpHost j;
    j.id = QStringLiteral("jump-fixed");
    j.name = QStringLiteral("堡垒机");
    j.host = QStringLiteral("jump.example.com");
    j.user = QStringLiteral("ops");
    j.port = 2200;
    j.identityFile = QStringLiteral("~/.ssh/jump");
    j.authMethod = SshAuthMethod::Agent;
    data.jumpHosts.append(j);

    SshProfile p;
    p.id = QStringLiteral("profile-fixed");
    p.name = QStringLiteral("数据库");
    p.group = QStringLiteral("生产环境");
    p.host = QStringLiteral("db.internal");
    p.user = QStringLiteral("postgres");
    p.port = 5432;
    p.identityFile = QStringLiteral("~/.ssh/db");
    p.extraArgs = QStringLiteral("-A");
    p.jumpHostIds = QStringList{j.id};
    p.backend = SshBackend::Builtin;
    p.authMethod = SshAuthMethod::Password;
    data.profiles.append(p);
    data.recentProfileIds = QStringList{p.id, QStringLiteral("missing-profile")};

    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));
    AppConfigData loaded;
    bool firstRun = true;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, &firstRun), qPrintable(error));
    QVERIFY(!firstRun);
    QCOMPARE(loaded.appearance.themeId, data.appearance.themeId);
    QCOMPARE(loaded.appearance.fontFamily, data.appearance.fontFamily);
    QCOMPARE(loaded.appearance.fontSize, 17);
    QVERIFY(qAbs(loaded.appearance.lineHeight - 1.4) < 1e-9);
    QCOMPARE(loaded.appearance.cursorStyle, CursorStyle::Bar);
    QCOMPARE(loaded.appearance.cursorBlink, false);
    QCOMPARE(loaded.appearance.showStatusBar, false);
    QCOMPARE(loaded.terminal.shell, data.terminal.shell);
    QCOMPARE(loaded.terminal.scrollbackLines, 9000);
    QCOMPARE(loaded.terminal.copyOnSelect, true);
    QCOMPARE(loaded.terminal.rightClickPaste, false);
    QCOMPARE(loaded.terminal.stickyCommandHeader, false);
    QCOMPARE(loaded.terminal.allowOsc52Clipboard, true);
    QCOMPARE(loaded.sftp.sortField, SftpSortField::Modified);
    QCOMPARE(loaded.sftp.sortAscending, false);
    QCOMPARE(loaded.sftp.directoriesFirst, false);
    QCOMPARE(loaded.sftp.searchMaxDirectories, 42);
    QCOMPARE(loaded.sftp.searchMaxEntries, 4200);
    QCOMPARE(loaded.sftp.searchMaxResults, 84);
    QCOMPARE(loaded.sftp.bookmarks,
             QStringList({QStringLiteral("/srv/data"), QStringLiteral("/var/log")}));
    QCOMPARE(loaded.ssh.connectTimeout, 25);
    QCOMPARE(loaded.ssh.keepAlive, false);
    QCOMPARE(loaded.window.hasGeometry, true);
    QCOMPARE(loaded.window.x, 120);
    QCOMPARE(loaded.window.width, 1500);
    QCOMPARE(loaded.window.maximized, true);
    QCOMPARE(loaded.window.hostTreeOpen, true);
    QCOMPARE(loaded.window.hostTreeWidth, 320);
    QCOMPARE(loaded.window.collapsedProfileGroups,
             QStringList({QStringLiteral("prod/region"),
                          QStringLiteral("公司/生产")}));
    QCOMPARE(loaded.session.restoreOnStartup, false);
    QCOMPARE(loaded.session.autoReconnectSsh, false);
    QCOMPARE(loaded.session.autoReconnectOnDisconnect, false);
    QCOMPARE(loaded.session.reconnectAttempts, 5);
    QCOMPARE(loaded.session.reconnectInterval, 7);
    QCOMPARE(loaded.jumpHosts.size(), 1);
    QCOMPARE(loaded.jumpHosts.first().name, QStringLiteral("堡垒机"));
    QCOMPARE(loaded.jumpHosts.first().port, 2200);
    QCOMPARE(loaded.jumpHosts.first().authMethod, SshAuthMethod::Agent);
    QCOMPARE(loaded.profiles.size(), 1);
    QCOMPARE(loaded.profiles.first().name, QStringLiteral("数据库"));
    QCOMPARE(loaded.profiles.first().group, QStringLiteral("生产环境"));
    QCOMPARE(loaded.profiles.first().jumpHostIds, QStringList{QStringLiteral("jump-fixed")});
    QCOMPARE(loaded.profiles.first().port, 5432);
    QCOMPARE(loaded.profiles.first().backend, SshBackend::Builtin);
    QCOMPARE(loaded.profiles.first().authMethod, SshAuthMethod::Password);
    QCOMPARE(loaded.recentProfileIds, QStringList{p.id});
    QVERIFY(QFile::exists(ConfigStore::configFilePath(dir.path())));
}

void TestConfigStore::recentProfilesAreTracked()
{
    AppConfigData data;
    const QStringList ids = {QStringLiteral("p1"), QStringLiteral("p2"),
                             QStringLiteral("p3"), QStringLiteral("p4")};
    for (const QString &id : ids) {
        SshProfile profile;
        profile.id = id;
        profile.name = id;
        profile.host = id + QStringLiteral(".example.com");
        data.profiles.append(profile);
    }
    data.recentProfileIds = QStringList{
        QStringLiteral("missing"), QStringLiteral("p2"), QStringLiteral("p1"),
        QStringLiteral("p2"), QStringLiteral("p3"), QStringLiteral("p4")};

    ConfigStore::normalize(&data);
    QCOMPARE(data.recentProfileIds,
             QStringList({QStringLiteral("p2"), QStringLiteral("p1"),
                          QStringLiteral("p3")}));

    ConfigStore::rememberRecentProfile(&data, QStringLiteral("p4"));
    QCOMPARE(data.recentProfileIds,
             QStringList({QStringLiteral("p4"), QStringLiteral("p2"),
                          QStringLiteral("p1")}));
    ConfigStore::rememberRecentProfile(&data, QStringLiteral("p1"));
    QCOMPARE(data.recentProfileIds,
             QStringList({QStringLiteral("p1"), QStringLiteral("p4"),
                          QStringLiteral("p2")}));
    ConfigStore::rememberRecentProfile(&data, QStringLiteral("missing"));
    QCOMPARE(data.recentProfileIds,
             QStringList({QStringLiteral("p1"), QStringLiteral("p4"),
                          QStringLiteral("p2")}));

    const AppConfigData loaded = ConfigStore::fromJson(ConfigStore::toJson(data));
    QCOMPARE(loaded.recentProfileIds, data.recentProfileIds);
}

void TestConfigStore::normalizeInvalidEntries()
{
    QJsonObject root;
    root.insert(QStringLiteral("appearance"),
                QJsonObject{{QStringLiteral("theme"), QStringLiteral("")},
                            {QStringLiteral("fontSize"), 1000},
                            {QStringLiteral("lineHeight"), 99.0},
                            {QStringLiteral("cursorStyle"), QStringLiteral("bogus")}});
    root.insert(QStringLiteral("terminal"),
                QJsonObject{{QStringLiteral("scrollback"), 5}});
    root.insert(QStringLiteral("sftp"),
                QJsonObject{{QStringLiteral("sortField"), QStringLiteral("bogus")},
                            {QStringLiteral("searchMaxDirectories"), 0},
                            {QStringLiteral("searchMaxEntries"), 100000000},
                            {QStringLiteral("searchMaxResults"), -5}});
    root.insert(QStringLiteral("jumpHosts"),
                QJsonArray{
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("dup")},
                                {QStringLiteral("host"), QStringLiteral("j1.example.com")},
                                {QStringLiteral("port"), 99999}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("dup")},
                                {QStringLiteral("host"), QStringLiteral("j2.example.com")},
                                {QStringLiteral("name"), QStringLiteral("")}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("bad")},
                                {QStringLiteral("host"), QStringLiteral("")}},
                    QStringLiteral("not an object"),
                });
    root.insert(QStringLiteral("profiles"),
                QJsonArray{
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("p1")},
                                {QStringLiteral("name"), QStringLiteral("  ")},
                                {QStringLiteral("host"), QStringLiteral("host1")},
                                {QStringLiteral("port"), 0},
                                {QStringLiteral("jumpHosts"),
                                 QJsonArray{QStringLiteral("dup"), QStringLiteral("missing"),
                                            QStringLiteral("dup")}}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("p1")},
                                {QStringLiteral("host"), QStringLiteral("host2")}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("empty")},
                                {QStringLiteral("host"), QStringLiteral("")}},
                });
    QStringList warnings;
    const AppConfigData data = ConfigStore::fromJson(root, &warnings);
    QCOMPARE(data.appearance.themeId, QStringLiteral("tabby-dark"));
    QCOMPARE(data.appearance.fontSize, 48);
    QVERIFY(data.appearance.lineHeight <= 2.0);
    QCOMPARE(data.appearance.cursorStyle, CursorStyle::Block);
    QCOMPARE(data.terminal.scrollbackLines, 100);
    QCOMPARE(data.sftp.sortField, SftpSortField::Name);
    QCOMPARE(data.sftp.searchMaxDirectories, 1);
    QCOMPARE(data.sftp.searchMaxEntries, kSftpSearchEntriesLimit);
    QCOMPARE(data.sftp.searchMaxResults, 1);

    QCOMPARE(data.jumpHosts.size(), 2);
    const QString firstId = data.jumpHosts.at(0).id;
    const QString secondId = data.jumpHosts.at(1).id;
    QVERIFY(!secondId.isEmpty());
    QVERIFY(firstId != secondId);
    QCOMPARE(data.jumpHosts.at(0).port, 22);
    QCOMPARE(data.jumpHosts.at(1).name, QStringLiteral("j2.example.com"));

    QCOMPARE(data.profiles.size(), 2);
    QCOMPARE(data.profiles.at(0).name, QStringLiteral("host1"));
    QCOMPARE(data.profiles.at(0).port, 22);
    QCOMPARE(data.profiles.at(0).jumpHostIds, QStringList{firstId});
    QVERIFY(!data.profiles.at(1).id.isEmpty());
    QVERIFY(data.profiles.at(0).id != data.profiles.at(1).id);
    QVERIFY(!warnings.isEmpty());
}

void TestConfigStore::sftpBookmarksNormalized()
{
    AppConfigData config;
    config.sftp.bookmarks = QStringList{
        QStringLiteral("/srv//data/"), QStringLiteral("/srv/data"),
        QStringLiteral("relative/path"), QStringLiteral("/bad\npath"),
        QStringLiteral("/var\\log")};
    for (int i = 0; i < 40; ++i)
        config.sftp.bookmarks.append(QStringLiteral("/bulk/%1").arg(i));

    ConfigStore::normalize(&config);
    QCOMPARE(config.sftp.bookmarks.size(), kSftpBookmarksLimit);
    QCOMPARE(config.sftp.bookmarks.at(0), QStringLiteral("/srv/data"));
    QCOMPARE(config.sftp.bookmarks.at(1), QStringLiteral("/var/log"));
    QCOMPARE(config.sftp.bookmarks.at(2), QStringLiteral("/bulk/0"));
    for (const QString &path : config.sftp.bookmarks) {
        QVERIFY(isValidSessionRemoteDirectory(path));
        QCOMPARE(config.sftp.bookmarks.count(path), 1);
    }
}

void TestConfigStore::corruptFileReportsError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile f(ConfigStore::configFilePath(dir.path()));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("{ this is not json");
    f.close();
    AppConfigData data;
    QString error;
    bool firstRun = true;
    QVERIFY(!ConfigStore::load(dir.path(), &data, &error, &firstRun));
    QVERIFY(!error.isEmpty());
    QVERIFY(!firstRun);
    QCOMPARE(data.appearance.themeId, QStringLiteral("tabby-dark"));
}

void TestConfigStore::loadSurfacesWarnings()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QJsonObject root;
    root.insert(QStringLiteral("version"), 3);
    root.insert(QStringLiteral("profiles"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("ok")},
                                       {QStringLiteral("name"), QStringLiteral("ok")},
                                       {QStringLiteral("host"), QStringLiteral("ok.example")}},
                           QStringLiteral("not-an-object")});
    QFile f(ConfigStore::configFilePath(dir.path()));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(QJsonDocument(root).toJson());
    f.close();
    AppConfigData data;
    QString error;
    QStringList warnings;
    bool firstRun = true;
    QVERIFY2(ConfigStore::load(dir.path(), &data, &error, &firstRun, &warnings),
             qPrintable(error));
    QVERIFY(!firstRun);
    QVERIFY(!warnings.isEmpty());
    QCOMPARE(data.profiles.size(), 1);
    QCOMPARE(data.profiles.first().host, QStringLiteral("ok.example"));
}

void TestConfigStore::loadCapsWarningsAndCountsOmitted()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QJsonArray profiles;
    for (int i = 0; i < 50; ++i)
        profiles.append(QStringLiteral("bad-entry-%1").arg(i));
    QJsonObject root;
    root.insert(QStringLiteral("version"), 3);
    root.insert(QStringLiteral("profiles"), profiles);
    QFile f(ConfigStore::configFilePath(dir.path()));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(QJsonDocument(root).toJson());
    f.close();
    AppConfigData data;
    QString error;
    QStringList warnings;
    int omitted = 0;
    bool firstRun = true;
    QVERIFY2(ConfigStore::load(dir.path(), &data, &error, &firstRun, &warnings, &omitted),
             qPrintable(error));
    QCOMPARE(warnings.size(), 32);
    QCOMPARE(omitted, 18);
    QVERIFY(data.profiles.isEmpty());
}

void TestConfigStore::invalidRootReportsError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile f(ConfigStore::configFilePath(dir.path()));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("[1, 2, 3]");
    f.close();
    AppConfigData data;
    QString error;
    QVERIFY(!ConfigStore::load(dir.path(), &data, &error, nullptr));
    QVERIFY(error.contains(QStringLiteral("JSON")));
}

void TestConfigStore::saveIsPrivate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString nested = dir.filePath(QStringLiteral("a/b/config"));
    AppConfigData data;
    QString error;
    QVERIFY2(ConfigStore::save(nested, data, &error), qPrintable(error));
    QVERIFY(ownerOnly(ConfigStore::configFilePath(nested)));
}

void TestConfigStore::configDirEnvironment()
{
    const QByteArray previous = qgetenv("ZETTY_CONFIG_DIR");
    qputenv("ZETTY_CONFIG_DIR", "/tmp/zetty-test-config-dir");
    QCOMPARE(ConfigStore::defaultConfigDir(), QStringLiteral("/tmp/zetty-test-config-dir"));
    if (previous.isEmpty())
        qunsetenv("ZETTY_CONFIG_DIR");
    else
        qputenv("ZETTY_CONFIG_DIR", previous);
}

void TestConfigStore::cursorStyleStrings()
{
    QCOMPARE(ConfigStore::cursorStyleToString(CursorStyle::Block), QStringLiteral("block"));
    QCOMPARE(ConfigStore::cursorStyleToString(CursorStyle::Bar), QStringLiteral("bar"));
    QCOMPARE(ConfigStore::cursorStyleToString(CursorStyle::Underline), QStringLiteral("underline"));
    QCOMPARE(ConfigStore::cursorStyleFromString(QStringLiteral("bar")), CursorStyle::Bar);
    QCOMPARE(ConfigStore::cursorStyleFromString(QStringLiteral("underLine")), CursorStyle::Underline);
    QCOMPARE(ConfigStore::cursorStyleFromString(QStringLiteral("nope")), CursorStyle::Block);
    QCOMPARE(ConfigStore::expandHome(QStringLiteral("~/x")),
             QDir::homePath() + QStringLiteral("/x"));
    QCOMPARE(ConfigStore::expandHome(QStringLiteral("~")), QDir::homePath());
}

void TestConfigStore::normalizedBackendAndAuth()
{
    QCOMPARE(ConfigStore::normalizedSshBackend(QStringLiteral(" BUILTIN ")),
             QStringLiteral("builtin"));
    QCOMPARE(ConfigStore::normalizedSshBackend(QStringLiteral("OpenSSH")),
             QStringLiteral("openssh"));
    QCOMPARE(ConfigStore::normalizedSshBackend(QStringLiteral("unknown")),
             QStringLiteral("openssh"));
    QCOMPARE(ConfigStore::normalizedAuthMethod(QStringLiteral("PASSWORD")),
             QStringLiteral("password"));
    QCOMPARE(ConfigStore::normalizedAuthMethod(QStringLiteral(" publicKey ")),
             QStringLiteral("publickey"));
    QCOMPARE(ConfigStore::normalizedAuthMethod(QStringLiteral("agent")),
             QStringLiteral("agent"));
    QCOMPARE(ConfigStore::normalizedAuthMethod(QStringLiteral("KEYBOARD-INTERACTIVE")),
             QStringLiteral("keyboard-interactive"));
    QCOMPARE(ConfigStore::normalizedAuthMethod(QStringLiteral("otp")),
             QStringLiteral("auto"));

    QJsonObject root;
    root.insert(QStringLiteral("jumpHosts"),
                QJsonArray{QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("jump")},
                    {QStringLiteral("host"), QStringLiteral("jump.example.com")},
                    {QStringLiteral("authMethod"), QStringLiteral("AGENT")}}});
    root.insert(QStringLiteral("profiles"),
                QJsonArray{QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("host")},
                                {QStringLiteral("host"), QStringLiteral("host.example.com")},
                                {QStringLiteral("backend"), QStringLiteral("BUILTIN")},
                                {QStringLiteral("authMethod"), QStringLiteral("Unknown")}},
                            QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("host-otp")},
                                {QStringLiteral("host"), QStringLiteral("otp.example.com")},
                                {QStringLiteral("backend"), QStringLiteral("builtin")},
                                {QStringLiteral("authMethod"),
                                 QStringLiteral("keyboard-interactive")}}});
    const AppConfigData data = ConfigStore::fromJson(root);
    QCOMPARE(data.jumpHosts.first().authMethod, SshAuthMethod::Agent);
    QCOMPARE(data.profiles.first().backend, SshBackend::Builtin);
    QCOMPARE(data.profiles.first().authMethod, SshAuthMethod::Auto);
    QCOMPARE(data.profiles.at(1).authMethod, SshAuthMethod::KeyboardInteractive);
    QVERIFY(data.session.restoreOnStartup);
    QVERIFY(data.session.autoReconnectSsh);
}

void TestConfigStore::hostGroupNormalization()
{
    AppConfigData data;
    auto addProfile = [&data](const QString &id, const QString &group) {
        SshProfile profile;
        profile.id = id;
        profile.name = id;
        profile.group = group;
        profile.host = id + QStringLiteral(".example.com");
        data.profiles.append(profile);
    };
    addProfile(QStringLiteral("p1"), QStringLiteral(" Prod "));
    addProfile(QStringLiteral("p2"), QStringLiteral("prod"));
    addProfile(QStringLiteral("p3"), QStringLiteral("Staging"));
    addProfile(QStringLiteral("p4"), QString());
    addProfile(QStringLiteral("p5"), QStringLiteral("staging"));
    addProfile(QStringLiteral("p6"), QStringLiteral("未分组"));
    addProfile(QStringLiteral("p7"), QStringLiteral(" 公司 // 生产 / 华北 "));
    addProfile(QStringLiteral("p8"), QStringLiteral("公司\\PROD\\华东"));
    addProfile(QStringLiteral("p9"), QStringLiteral("公司/prod/华南"));

    ConfigStore::normalize(&data);
    QCOMPARE(data.profiles.at(0).group, QStringLiteral("Prod"));
    QCOMPARE(data.profiles.at(1).group, QStringLiteral("Prod"));
    QCOMPARE(data.profiles.at(2).group, QStringLiteral("Staging"));
    QVERIFY(data.profiles.at(3).group.isEmpty());
    QCOMPARE(data.profiles.at(4).group, QStringLiteral("Staging"));
    QVERIFY(data.profiles.at(5).group.isEmpty());
    QCOMPARE(data.profiles.at(6).group, QStringLiteral("公司/生产/华北"));
    QCOMPARE(data.profiles.at(7).group, QStringLiteral("公司/PROD/华东"));
    QCOMPARE(data.profiles.at(8).group, QStringLiteral("公司/PROD/华南"));
    QCOMPARE(ConfigStore::profileGroupSegments(data.profiles.at(6).group),
             QStringList({QStringLiteral("公司"), QStringLiteral("生产"),
                          QStringLiteral("华北")}));
    QCOMPARE(ConfigStore::profileGroupNames(data.profiles),
             QStringList({QStringLiteral("Prod"), QStringLiteral("Staging"),
                          QStringLiteral("公司/PROD/华东"),
                          QStringLiteral("公司/PROD/华南"),
                          QStringLiteral("公司/生产/华北")}));

    // Missing group fields in older configs read as "ungrouped".
    const AppConfigData legacy = ConfigStore::fromJson(QJsonObject{
        {QStringLiteral("profiles"),
         QJsonArray{QJsonObject{
             {QStringLiteral("id"), QStringLiteral("legacy")},
             {QStringLiteral("host"), QStringLiteral("legacy.example.com")}}}}});
    QCOMPARE(legacy.profiles.size(), 1);
    QVERIFY(legacy.profiles.first().group.isEmpty());
}

void TestConfigStore::terminalClipboardDefaultsAndMigration()
{
    QJsonObject v1Root;
    v1Root.insert(QStringLiteral("version"), 1);
    v1Root.insert(QStringLiteral("terminal"),
                  QJsonObject{{QStringLiteral("copyOnSelect"), true},
                              {QStringLiteral("rightClickPaste"), true},
                              {QStringLiteral("allowOsc52Clipboard"), true}});
    const AppConfigData migratedV1 = ConfigStore::fromJson(v1Root);
    QVERIFY(!migratedV1.terminal.copyOnSelect);
    QVERIFY(!migratedV1.terminal.rightClickPaste);
    QVERIFY(!migratedV1.terminal.allowOsc52Clipboard);
    QCOMPARE(migratedV1.version, 3);

    QJsonObject v2Root;
    v2Root.insert(QStringLiteral("version"), 2);
    v2Root.insert(QStringLiteral("terminal"),
                  QJsonObject{{QStringLiteral("copyOnSelect"), true},
                              {QStringLiteral("rightClickPaste"), true},
                              {QStringLiteral("allowOsc52Clipboard"), true}});
    const AppConfigData migratedV2 = ConfigStore::fromJson(v2Root);
    QVERIFY(!migratedV2.terminal.copyOnSelect);
    QVERIFY(!migratedV2.terminal.rightClickPaste);
    QVERIFY(!migratedV2.terminal.allowOsc52Clipboard);
    QCOMPARE(migratedV2.version, 3);

    QJsonObject currentRoot;
    currentRoot.insert(QStringLiteral("version"), 3);
    currentRoot.insert(QStringLiteral("terminal"),
                       QJsonObject{{QStringLiteral("copyOnSelect"), true},
                                   {QStringLiteral("rightClickPaste"), true},
                                   {QStringLiteral("allowOsc52Clipboard"), true}});
    const AppConfigData current = ConfigStore::fromJson(currentRoot);
    QVERIFY(current.terminal.copyOnSelect);
    QVERIFY(current.terminal.rightClickPaste);
    QVERIFY(current.terminal.allowOsc52Clipboard);
}

void TestConfigStore::savedSessionRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    JumpHost jump;
    jump.id = QStringLiteral("jump-1");
    jump.name = QStringLiteral("堡垒机");
    jump.host = QStringLiteral("jump.example.com");
    data.jumpHosts.append(jump);
    SshProfile profile;
    profile.id = QStringLiteral("profile-1");
    profile.name = QStringLiteral("数据库");
    profile.host = QStringLiteral("db.internal");
    profile.user = QStringLiteral("postgres");
    profile.jumpHostIds = QStringList{jump.id};
    data.profiles.append(profile);

    SessionNodeState sshPane;
    sshPane.request = SessionRequest::ssh(profile.id);
    sshPane.request.remoteDirectory = QStringLiteral("/srv/it's data");
    SessionNodeState localPane;
    localPane.request = SessionRequest::local();
    SessionNodeState split;
    split.isSplit = true;
    split.orientation = Qt::Vertical;
    split.sizes = {320, 760};
    split.children = {sshPane, localPane};
    SessionTabState firstTab;
    firstTab.root = split;
    firstTab.customTitle = QStringLiteral("  数据库终端  ");
    SessionTabState secondTab;
    secondTab.root = localPane;
    secondTab.root.request = SessionRequest::local(QStringLiteral("Debian"));
    data.terminal.defaultWslDistribution = QStringLiteral("Debian");
    data.terminal.wslWorkingDirectory = QStringLiteral("/home/dev");
    data.savedSession.tabs = {firstTab, secondTab};
    data.savedSession.activeTab = 1;

    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));
    AppConfigData loaded;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, nullptr), qPrintable(error));
    QCOMPARE(loaded.savedSession.activeTab, 1);
    QCOMPARE(loaded.savedSession.tabs.size(), 2);
    const SessionNodeState &root = loaded.savedSession.tabs.first().root;
    QVERIFY(root.isSplit);
    QCOMPARE(root.orientation, Qt::Vertical);
    QCOMPARE(root.children.size(), 2);
    QCOMPARE(root.sizes, QVector<int>({320, 760}));
    QVERIFY(!root.children.at(0).isSplit);
    QCOMPARE(root.children.at(0).request.profileId, QStringLiteral("profile-1"));
    QCOMPARE(root.children.at(0).request.remoteDirectory, QStringLiteral("/srv/it's data"));
    QVERIFY(root.children.at(1).request.isLocal);
    QVERIFY(loaded.savedSession.tabs.at(1).root.isSplit == false);
    QVERIFY(loaded.savedSession.tabs.at(1).root.request.isLocal);
    QVERIFY(root.children.at(1).request.wslDistribution.isEmpty());
    QCOMPARE(loaded.savedSession.tabs.at(1).root.request.wslDistribution, QStringLiteral("Debian"));
    QCOMPARE(loaded.terminal.defaultWslDistribution, QStringLiteral("Debian"));
    QCOMPARE(loaded.terminal.wslWorkingDirectory, QStringLiteral("/home/dev"));
    QCOMPARE(loaded.savedSession.tabs.first().customTitle, QStringLiteral("数据库终端"));
    QVERIFY(loaded.savedSession.tabs.at(1).customTitle.isEmpty());
}

void TestConfigStore::savedSessionRemoteDirectoryValidated()
{
    AppConfigData data;
    SshProfile profile;
    profile.id = QStringLiteral("profile-remote-dir");
    profile.name = QStringLiteral("主机");
    profile.host = QStringLiteral("example.com");
    profile.user = QStringLiteral("user");
    data.profiles.append(profile);

    SessionNodeState valid;
    valid.request = SessionRequest::ssh(profile.id);
    valid.request.remoteDirectory = QStringLiteral("/srv/data");
    SessionNodeState relative;
    relative.request = SessionRequest::ssh(profile.id);
    relative.request.remoteDirectory = QStringLiteral("relative/path");
    SessionNodeState multiline;
    multiline.request = SessionRequest::ssh(profile.id);
    multiline.request.remoteDirectory = QStringLiteral("/srv/data\nrm -rf /");
    SessionNodeState local;
    local.request = SessionRequest::local();
    local.request.remoteDirectory = QStringLiteral("/tmp");
    SessionTabState tab;
    tab.root.isSplit = true;
    tab.root.orientation = Qt::Horizontal;
    tab.root.children = {valid, relative, multiline, local};
    data.savedSession.tabs = {tab};

    ConfigStore::normalize(&data);
    QCOMPARE(data.savedSession.tabs.size(), 1);
    const SessionNodeState &root = data.savedSession.tabs.first().root;
    QVERIFY(root.isSplit);
    QCOMPARE(root.children.size(), 4);
    QCOMPARE(root.children.at(0).request.remoteDirectory, QStringLiteral("/srv/data"));
    QVERIFY(root.children.at(1).request.remoteDirectory.isEmpty());
    QVERIFY(root.children.at(2).request.remoteDirectory.isEmpty());
    QVERIFY(root.children.at(3).request.isLocal);
    QVERIFY(root.children.at(3).request.remoteDirectory.isEmpty());
}

void TestConfigStore::savedSessionPrunedAgainstProfiles()
{
    AppConfigData data;
    SessionNodeState localPane;
    localPane.request = SessionRequest::local();
    SessionNodeState missingPane;
    missingPane.request = SessionRequest::ssh(QStringLiteral("removed-profile"));
    SessionNodeState split;
    split.isSplit = true;
    split.orientation = Qt::Horizontal;
    split.children = {localPane, missingPane};
    SessionTabState tab;
    tab.root = split;
    tab.customTitle = QLatin1Char(' ') + QString(100, QLatin1Char('x'))
        + QLatin1Char(' ');
    SessionTabState removedTab;
    removedTab.root = missingPane;
    data.savedSession.tabs = {tab, removedTab};
    data.savedSession.activeTab = 99;

    ConfigStore::normalize(&data);
    QCOMPARE(data.savedSession.tabs.size(), 1);
    QVERIFY(!data.savedSession.tabs.first().root.isSplit);
    QVERIFY(data.savedSession.tabs.first().root.request.isLocal);
    QCOMPARE(data.savedSession.tabs.first().customTitle.size(), 80);
    QVERIFY(data.savedSession.tabs.first().customTitle.startsWith(QStringLiteral("x")));
    QCOMPARE(data.savedSession.activeTab, 0);
}

void TestConfigStore::tunnelRoundTripAndNormalization()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    SshProfile profile;
    profile.id = QStringLiteral("prod");
    profile.name = QStringLiteral("生产");
    profile.host = QStringLiteral("prod.example.com");
    data.profiles.append(profile);

    SshTunnel tunnel;
    tunnel.id = QStringLiteral("tunnel-1");
    tunnel.name = QStringLiteral("数据库");
    tunnel.profileId = profile.id;
    tunnel.type = TunnelType::Local;
    tunnel.listenAddress = QStringLiteral("127.0.0.1");
    tunnel.listenPort = 15432;
    tunnel.targetHost = QStringLiteral("db.internal");
    tunnel.targetPort = 5432;
    tunnel.autoStart = true;
    data.tunnels.append(tunnel);

    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));
    AppConfigData loaded;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, nullptr), qPrintable(error));
    QCOMPARE(loaded.tunnels.size(), 1);
    QCOMPARE(loaded.tunnels.first().id, tunnel.id);
    QCOMPARE(loaded.tunnels.first().name, tunnel.name);
    QCOMPARE(loaded.tunnels.first().profileId, profile.id);
    QCOMPARE(loaded.tunnels.first().type, TunnelType::Local);
    QCOMPARE(loaded.tunnels.first().listenPort, 15432);
    QCOMPARE(loaded.tunnels.first().targetHost, QStringLiteral("db.internal"));
    QCOMPARE(loaded.tunnels.first().targetPort, 5432);
    QCOMPARE(loaded.tunnels.first().autoStart, true);

    AppConfigData normalized;
    SshProfile other = profile;
    other.id = QStringLiteral("other");
    normalized.profiles = {profile, other};
    normalized.tunnels.append(tunnel);
    SshTunnel noProfile = tunnel;
    noProfile.id = QStringLiteral("missing-profile");
    noProfile.profileId = QStringLiteral("nope");
    normalized.tunnels.append(noProfile);
    SshTunnel dynamicTunnel = tunnel;
    dynamicTunnel.id = QStringLiteral("dynamic");
    dynamicTunnel.type = TunnelType::Dynamic;
    dynamicTunnel.targetHost = QStringLiteral("stale");
    dynamicTunnel.targetPort = 99;
    dynamicTunnel.listenPort = 1080;
    normalized.tunnels.append(dynamicTunnel);
    SshTunnel invalid = tunnel;
    invalid.id = QStringLiteral("invalid");
    invalid.listenPort = 0;
    normalized.tunnels.append(invalid);
    ConfigStore::normalize(&normalized);
    QCOMPARE(normalized.tunnels.size(), 2);
    bool foundDynamic = false;
    bool foundLocal = false;
    for (const SshTunnel &t : normalized.tunnels) {
        if (t.id == QStringLiteral("dynamic")) {
            foundDynamic = true;
            QCOMPARE(t.type, TunnelType::Dynamic);
            QVERIFY(t.targetHost.isEmpty());
            QCOMPARE(t.targetPort, 0);
        }
        if (t.id == tunnel.id) {
            foundLocal = true;
            QCOMPARE(t.name, tunnel.name);
        }
    }
    QVERIFY(foundDynamic);
    QVERIFY(foundLocal);
}

void TestConfigStore::socksAuthRoundTripAndNormalization()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SshProfile profile;
    profile.id = QStringLiteral("prod");
    profile.name = QStringLiteral("生产");
    profile.host = QStringLiteral("prod.example.com");
    AppConfigData data;
    data.profiles.append(profile);

    SshTunnel dynamic;
    dynamic.id = QStringLiteral("socks-auth");
    dynamic.name = QStringLiteral("SOCKS 认证");
    dynamic.profileId = profile.id;
    dynamic.type = TunnelType::Dynamic;
    dynamic.listenAddress = QStringLiteral("127.0.0.1");
    dynamic.listenPort = 1080;
    dynamic.socksUsername = QStringLiteral("proxy-user");
    data.tunnels.append(dynamic);

    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));
    AppConfigData loaded;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, nullptr), qPrintable(error));
    QCOMPARE(loaded.tunnels.size(), 1);
    QCOMPARE(loaded.tunnels.first().socksUsername, QStringLiteral("proxy-user"));

    AppConfigData normalized;
    normalized.profiles.append(profile);
    normalized.tunnels.append(dynamic);
    SshTunnel local = dynamic;
    local.id = QStringLiteral("local-auth");
    local.type = TunnelType::Local;
    local.targetHost = QStringLiteral("127.0.0.1");
    local.targetPort = 5432;
    normalized.tunnels.append(local);
    SshTunnel tooLong = dynamic;
    tooLong.id = QStringLiteral("too-long");
    tooLong.socksUsername = QString(256, QLatin1Char('x'));
    normalized.tunnels.append(tooLong);
    ConfigStore::normalize(&normalized);
    QCOMPARE(normalized.tunnels.size(), 3);
    bool sawDynamic = false;
    for (const SshTunnel &tunnel : normalized.tunnels) {
        if (tunnel.id == dynamic.id) {
            sawDynamic = true;
            QCOMPARE(tunnel.socksUsername, QStringLiteral("proxy-user"));
        } else if (tunnel.id == local.id) {
            QVERIFY(tunnel.socksUsername.isEmpty());
        } else if (tunnel.id == tooLong.id) {
            QVERIFY(tunnel.socksUsername.isEmpty());
        }
    }
    QVERIFY(sawDynamic);
}

void TestConfigStore::proxyRoundTripAndNormalization()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    SshProfile plain;
    plain.id = QStringLiteral("plain");
    plain.name = QStringLiteral("Plain");
    plain.host = QStringLiteral("plain.example");
    data.profiles.append(plain);

    SshProfile proxied;
    proxied.id = QStringLiteral("proxied");
    proxied.name = QStringLiteral("Proxied");
    proxied.host = QStringLiteral("target.example");
    proxied.proxy.type = ProxyType::Socks5;
    proxied.proxy.host = QStringLiteral(" [::1] ");
    proxied.proxy.port = 1080;
    proxied.proxy.authEnabled = true;
    proxied.proxy.username = QStringLiteral("alice");
    data.profiles.append(proxied);

    SshProfile invalidProxy;
    invalidProxy.id = QStringLiteral("invalid");
    invalidProxy.name = QStringLiteral("Invalid");
    invalidProxy.host = QStringLiteral("invalid.example");
    invalidProxy.proxy.type = ProxyType::Http;
    invalidProxy.proxy.host = QStringLiteral("bad host");
    invalidProxy.proxy.port = 8080;
    data.profiles.append(invalidProxy);

    data.terminal.localProxyEnabled = true;
    data.terminal.localProxyType = ProxyType::Socks5;
    data.terminal.localProxyHost = QStringLiteral(" [::1] ");
    data.terminal.localProxyPort = 1080;
    data.terminal.localProxyNoProxy = QStringLiteral("localhost,127.0.0.1");

    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));

    // Profiles without proxy should omit the "proxy" JSON object.
    QFile file(ConfigStore::configFilePath(dir.path()));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    const QJsonArray profiles = root.value(QStringLiteral("profiles")).toArray();
    QVERIFY(!profiles.at(0).toObject().contains(QStringLiteral("proxy")));
    QVERIFY(profiles.at(1).toObject().contains(QStringLiteral("proxy")));

    AppConfigData loaded;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, nullptr), qPrintable(error));
    QCOMPARE(loaded.profiles.size(), 3);
    QCOMPARE(loaded.profiles.at(0).proxy.type, ProxyType::None);
    QCOMPARE(loaded.profiles.at(1).proxy.type, ProxyType::Socks5);
    QCOMPARE(loaded.profiles.at(1).proxy.host, QStringLiteral("::1"));
    QCOMPARE(loaded.profiles.at(1).proxy.port, 1080);
    QVERIFY(loaded.profiles.at(1).proxy.authEnabled);
    QCOMPARE(loaded.profiles.at(1).proxy.username, QStringLiteral("alice"));
    QCOMPARE(loaded.profiles.at(2).proxy.type, ProxyType::None);
    QVERIFY(loaded.terminal.localProxyEnabled);
    QCOMPARE(loaded.terminal.localProxyType, ProxyType::Socks5);
    QCOMPARE(loaded.terminal.localProxyHost, QStringLiteral("::1"));
    QCOMPARE(loaded.terminal.localProxyPort, 1080);
    QCOMPARE(loaded.terminal.localProxyNoProxy, QStringLiteral("localhost,127.0.0.1"));
}

void TestConfigStore::reconnectSettingsAreClamped()
{
    AppConfigData data;
    data.session.reconnectAttempts = 0;
    data.session.reconnectInterval = 999;
    ConfigStore::normalize(&data);
    QCOMPARE(data.session.reconnectAttempts, 1);
    QCOMPARE(data.session.reconnectInterval, 60);

    data.session.reconnectAttempts = 99;
    data.session.reconnectInterval = -4;
    ConfigStore::normalize(&data);
    QCOMPARE(data.session.reconnectAttempts, 10);
    QCOMPARE(data.session.reconnectInterval, 1);
}

void TestConfigStore::windowHostTreeSettingsPersistAndValidate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    data.window.hostTreeOpen = true;
    data.window.hostTreeWidth = 999;
    data.window.collapsedProfileGroups = QStringList{
        QStringLiteral(" Prod / Region "), QStringLiteral("prod/region"),
        QStringLiteral("公司\\生产"), QStringLiteral("公司/生产"),
        QStringLiteral("未分组"), QStringLiteral("/"),
        QStringLiteral("__recent__"), QStringLiteral("__RECENT__")};
    ConfigStore::normalize(&data);
    QCOMPARE(data.window.hostTreeWidth, kHostTreeWidthMax);
    QCOMPARE(data.window.collapsedProfileGroups,
             QStringList({QStringLiteral("prod/region"),
                          QStringLiteral("公司/生产"),
                          QStringLiteral("__recent__")}));

    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));
    AppConfigData loaded;
    bool firstRun = true;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, &firstRun),
             qPrintable(error));
    QVERIFY(loaded.window.hostTreeOpen);
    QCOMPARE(loaded.window.hostTreeWidth, kHostTreeWidthMax);
    QCOMPARE(loaded.window.collapsedProfileGroups,
             data.window.collapsedProfileGroups);

    AppConfigData narrowWindow;
    narrowWindow.window.hostTreeWidth = 20;
    ConfigStore::normalize(&narrowWindow);
    QCOMPARE(narrowWindow.window.hostTreeWidth, kHostTreeWidthMin);
    AppConfigData large;
    large.window.hostTreeWidth = 2000;
    ConfigStore::normalize(&large);
    QCOMPARE(large.window.hostTreeWidth, kHostTreeWidthMax);

    // Older configs without the new window keys keep safe defaults.
    const AppConfigData legacy = ConfigStore::fromJson(QJsonObject{
        {QStringLiteral("window"),
         QJsonObject{{QStringLiteral("width"), 1200},
                     {QStringLiteral("height"), 800}}}});
    QVERIFY(!legacy.window.hostTreeOpen);
    QCOMPARE(legacy.window.hostTreeWidth, kHostTreeWidthDefault);
    QVERIFY(legacy.window.collapsedProfileGroups.isEmpty());

    // Numeric out-of-range values are clamped; wrong types fall back.
    const AppConfigData clamped = ConfigStore::fromJson(QJsonObject{
        {QStringLiteral("window"),
         QJsonObject{{QStringLiteral("hostTreeOpen"), true},
                     {QStringLiteral("hostTreeWidth"), 5}}}});
    QVERIFY(clamped.window.hostTreeOpen);
    QCOMPARE(clamped.window.hostTreeWidth, kHostTreeWidthMin);
    const AppConfigData invalidType = ConfigStore::fromJson(QJsonObject{
        {QStringLiteral("window"),
         QJsonObject{{QStringLiteral("hostTreeWidth"),
                      QStringLiteral("not-a-number")}}}});
    QCOMPARE(invalidType.window.hostTreeWidth, kHostTreeWidthDefault);
}

void TestConfigStore::vaultSettingsPersistAndClamp()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    AppConfigData defaults;
    QCOMPARE(defaults.vault.autoLockMinutes, 15);
    QCOMPARE(defaults.vault.clipboardClearSeconds, 30);
    QVERIFY(defaults.vault.showStatusBarIndicator);

    AppConfigData data;
    data.vault.autoLockMinutes = 60;
    data.vault.clipboardClearSeconds = 45;
    data.vault.showStatusBarIndicator = false;
    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));

    AppConfigData loaded;
    bool firstRun = true;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, &firstRun),
             qPrintable(error));
    QCOMPARE(loaded.vault.autoLockMinutes, 60);
    QCOMPARE(loaded.vault.clipboardClearSeconds, 45);
    QVERIFY(!loaded.vault.showStatusBarIndicator);

    // Zero explicitly disables auto-lock and clipboard auto-clear.
    AppConfigData disabled;
    disabled.vault.autoLockMinutes = 0;
    disabled.vault.clipboardClearSeconds = 0;
    ConfigStore::normalize(&disabled);
    QCOMPARE(disabled.vault.autoLockMinutes, 0);
    QCOMPARE(disabled.vault.clipboardClearSeconds, 0);

    // Out-of-range non-zero values clamp cleanly.
    AppConfigData clampedHigh;
    clampedHigh.vault.autoLockMinutes = 9999;
    clampedHigh.vault.clipboardClearSeconds = 9999;
    ConfigStore::normalize(&clampedHigh);
    QCOMPARE(clampedHigh.vault.autoLockMinutes, 240);
    QCOMPARE(clampedHigh.vault.clipboardClearSeconds, 300);

    AppConfigData clampedLow;
    clampedLow.vault.autoLockMinutes = -5;
    clampedLow.vault.clipboardClearSeconds = 2;
    ConfigStore::normalize(&clampedLow);
    QCOMPARE(clampedLow.vault.autoLockMinutes, 0);
    QCOMPARE(clampedLow.vault.clipboardClearSeconds, 5);

    // Legacy configs missing "vault" keep safe defaults.
    const AppConfigData legacy = ConfigStore::fromJson(QJsonObject{});
    QCOMPARE(legacy.vault.autoLockMinutes, 15);
    QCOMPARE(legacy.vault.clipboardClearSeconds, 30);
    QVERIFY(legacy.vault.showStatusBarIndicator);
}

void TestConfigStore::credentialIdentitiesPersistAndPruneDangling()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    AppConfigData data;
    CredentialIdentity id1;
    id1.id = QStringLiteral("id-prod");
    id1.name = QStringLiteral("公司生产");
    id1.username = QStringLiteral("ops");
    id1.authMethod = SshAuthMethod::Password;
    data.credentialIdentities.append(id1);

    JumpHost jump;
    jump.id = QStringLiteral("j1");
    jump.name = QStringLiteral("堡垒");
    jump.host = QStringLiteral("jump.example");
    jump.credentialIdentityId = QStringLiteral("id-prod");
    data.jumpHosts.append(jump);

    SshProfile p1;
    p1.id = QStringLiteral("p1");
    p1.name = QStringLiteral("应用 A");
    p1.host = QStringLiteral("a.example");
    p1.credentialIdentityId = QStringLiteral("id-prod");
    data.profiles.append(p1);

    SshProfile p2;
    p2.id = QStringLiteral("p2");
    p2.name = QStringLiteral("应用 B");
    p2.host = QStringLiteral("b.example");
    p2.credentialIdentityId = QStringLiteral("deleted-identity");
    data.profiles.append(p2);

    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));

    AppConfigData loaded;
    bool firstRun = true;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, &firstRun),
             qPrintable(error));
    QCOMPARE(loaded.credentialIdentities.size(), 1);
    QCOMPARE(loaded.credentialIdentities.at(0).id, QStringLiteral("id-prod"));
    QCOMPARE(loaded.credentialIdentities.at(0).name, QStringLiteral("公司生产"));
    QCOMPARE(loaded.jumpHosts.at(0).credentialIdentityId, QStringLiteral("id-prod"));
    QCOMPARE(loaded.profiles.at(0).credentialIdentityId, QStringLiteral("id-prod"));
    QVERIFY(loaded.profiles.at(1).credentialIdentityId.isEmpty());
}

void TestConfigStore::i18nLanguageNormalizationAndPersistence()
{
    QCOMPARE(I18n::normalizeLanguage(QString()), QStringLiteral("system"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("auto")), QStringLiteral("system"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("zh")), QStringLiteral("zh_CN"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("zh-Hans")), QStringLiteral("zh_CN"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("zh_SG")), QStringLiteral("zh_CN"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("zh-TW")), QStringLiteral("zh_TW"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("zh_HK")), QStringLiteral("zh_TW"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("zh-Hant")), QStringLiteral("zh_TW"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("en")), QStringLiteral("en_US"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("en-GB")), QStringLiteral("en_US"));
    QCOMPARE(I18n::normalizeLanguage(QStringLiteral("unknown")), QStringLiteral("system"));

    QCOMPARE(I18n::resolveLanguage(QStringLiteral("en_US"), QLocale(QStringLiteral("zh_CN"))),
             QStringLiteral("en_US"));
    QCOMPARE(I18n::resolveLanguage(QStringLiteral("system"), QLocale(QStringLiteral("zh_CN"))),
             QStringLiteral("zh_CN"));
    QCOMPARE(I18n::resolveLanguage(QStringLiteral("system"), QLocale(QStringLiteral("zh_TW"))),
             QStringLiteral("zh_TW"));
    QCOMPARE(I18n::resolveLanguage(QStringLiteral("system"), QLocale(QStringLiteral("en_US"))),
             QStringLiteral("en_US"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    data.appearance.language = QStringLiteral("zh-HK");
    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));

    AppConfigData loaded;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, nullptr), qPrintable(error));
    QCOMPARE(loaded.appearance.language, QStringLiteral("zh_TW"));
}

QTEST_GUILESS_MAIN(TestConfigStore)
#include "test_configstore.moc"
