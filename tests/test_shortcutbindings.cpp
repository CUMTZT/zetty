#include "core/CredentialVault.h"
#include "core/Models.h"
#include "core/ShortcutModel.h"
#include "ui/MainWindow.h"
#include "ui/SettingsDialog.h"
#include "ui/ZTabBar.h"

#include <QKeySequenceEdit>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestShortcutBindings : public QObject {
    Q_OBJECT

private slots:
    void customBindingOpensTab();
    void maximizePaneShortcut();
    void overriddenDefaultNoLongerFires();
    void settingsEditorUpdatesConfig();
    void shortcutConflictMarkersRefreshBothEditors();
    void resetRestoresDefault();
    void everyConfigurableActionHasEditor();
    void shortcutsAndAboutAreSeparatePages();
    void sftpPreferencesPageUpdatesConfig();
};

void TestShortcutBindings::customBindingOpensTab()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    ShortcutState state;
    state.keys = QStringList{QStringLiteral("Ctrl+Alt+N")};
    config.shortcuts.insert(QStringLiteral("new-local"), state);

    MainWindow window(dir.path(), config, {}, false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();
    auto *bar = window.findChild<ZTabBar *>();
    QVERIFY(bar);
    QCOMPARE(bar->count(), 0);

    QTest::keyClick(&window, Qt::Key_N, Qt::ControlModifier | Qt::AltModifier);
    QTRY_COMPARE(bar->count(), 1);
    window.close();
}

void TestShortcutBindings::maximizePaneShortcut()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");

    MainWindow window(dir.path(), config, {}, false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();
    QTest::keyClick(&window, Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(window.findChildren<Pane *>().size(), 1);
    QTest::keyClick(&window, Qt::Key_E, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(window.findChildren<Pane *>().size(), 2);
    auto *tab = window.findChild<TabPage *>();
    QVERIFY(tab);
    QVERIFY(!tab->isPaneMaximized());

    QTest::keyClick(&window, Qt::Key_M, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(tab->isPaneMaximized());
    QTest::keyClick(&window, Qt::Key_M, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(!tab->isPaneMaximized());
    window.close();
}

void TestShortcutBindings::overriddenDefaultNoLongerFires()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    ShortcutState state;
    state.keys = QStringList{QStringLiteral("Ctrl+Alt+N")};
    config.shortcuts.insert(QStringLiteral("new-local"), state);

    MainWindow window(dir.path(), config, {}, false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();
    auto *bar = window.findChild<ZTabBar *>();
    QVERIFY(bar);
    QTest::keyClick(&window, Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
    QTest::qWait(50);
    QCOMPARE(bar->count(), 0);
    window.close();
}

void TestShortcutBindings::settingsEditorUpdatesConfig()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("shortcuts"));
    auto *edit = dialog.findChild<QKeySequenceEdit *>(QStringLiteral("shortcut_split-right"));
    QVERIFY(edit);
    QCOMPARE(edit->keySequence(), QKeySequence(QStringLiteral("Ctrl+Shift+E")));

    edit->setKeySequence(QKeySequence(QStringLiteral("Ctrl+Alt+Right")));
    const ShortcutState state = dialog.data().shortcuts.value(QStringLiteral("split-right"));
    QCOMPARE(state.keys, QStringList{QStringLiteral("Ctrl+Alt+Right")});
}

void TestShortcutBindings::shortcutConflictMarkersRefreshBothEditors()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("shortcuts"));
    auto *first = dialog.findChild<QKeySequenceEdit *>(QStringLiteral("shortcut_split-right"));
    auto *second = dialog.findChild<QKeySequenceEdit *>(QStringLiteral("shortcut_split-down"));
    QVERIFY(first);
    QVERIFY(second);
    auto *firstLine = first->findChild<QLineEdit *>();
    auto *secondLine = second->findChild<QLineEdit *>();
    QVERIFY(firstLine);
    QVERIFY(secondLine);
    QVERIFY(!firstLine->property("shortcutConflict").toBool());
    QVERIFY(!secondLine->property("shortcutConflict").toBool());

    first->setKeySequence(second->keySequence());
    QVERIFY(firstLine->property("shortcutConflict").toBool());
    QVERIFY(secondLine->property("shortcutConflict").toBool());

    first->setKeySequence(QKeySequence());
    QVERIFY(!firstLine->property("shortcutConflict").toBool());
    QVERIFY(!secondLine->property("shortcutConflict").toBool());
}

void TestShortcutBindings::resetRestoresDefault()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    ShortcutState state;
    state.keys = QStringList{QStringLiteral("Ctrl+Alt+O")};
    config.shortcuts.insert(QStringLiteral("split-down"), state);
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("shortcuts"));
    auto *edit = dialog.findChild<QKeySequenceEdit *>(QStringLiteral("shortcut_split-down"));
    QVERIFY(edit);
    QCOMPARE(edit->keySequence(), QKeySequence(QStringLiteral("Ctrl+Alt+O")));

    edit->setKeySequence(QKeySequence());
    QVERIFY(!dialog.data().shortcuts.contains(QStringLiteral("split-down")));
}

void TestShortcutBindings::everyConfigurableActionHasEditor()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("shortcuts"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    for (const ShortcutSpec &spec : shortcutSpecs()) {
        if (!spec.userConfigurable)
            continue;
        auto *edit = dialog.findChild<QKeySequenceEdit *>(
            QStringLiteral("shortcut_%1").arg(spec.id));
        QVERIFY2(edit, qPrintable(spec.id));
        QVERIFY2(edit->isVisible(), qPrintable(spec.id));
        QVERIFY2(!edit->keySequence().isEmpty(), qPrintable(spec.id));
    }
    dialog.close();
}

void TestShortcutBindings::shortcutsAndAboutAreSeparatePages()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("about"));

    QPushButton *shortcutsNav = nullptr;
    QPushButton *aboutNav = nullptr;
    bool combined = false;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->property("role").toString() != QLatin1String("nav"))
            continue;
        const QString name = button->accessibleName();
        if (name == QStringLiteral("快捷键"))
            shortcutsNav = button;
        else if (name == QStringLiteral("关于"))
            aboutNav = button;
        else if (name == QStringLiteral("快捷键与关于"))
            combined = true;
    }
    QVERIFY(shortcutsNav);
    QVERIFY(aboutNav);
    QVERIFY(!combined);
    QVERIFY(aboutNav->isChecked());
    dialog.close();
}

void TestShortcutBindings::sftpPreferencesPageUpdatesConfig()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.sftp.sortField = QStringLiteral("modified");
    config.sftp.sortAscending = false;
    config.sftp.directoriesFirst = false;
    config.sftp.searchMaxDirectories = 123;
    config.sftp.searchMaxEntries = 4567;
    config.sftp.searchMaxResults = 89;
    config.sftp.bookmarks = QStringList{QStringLiteral("/srv"), QStringLiteral("/var/log")};
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("sftp"));

    auto *sortField =
        dialog.findChild<QComboBox *>(QStringLiteral("sftpSortFieldCombo"));
    auto *sortAscending =
        dialog.findChild<QCheckBox *>(QStringLiteral("sftpSortAscendingCheck"));
    auto *directoriesFirst =
        dialog.findChild<QCheckBox *>(QStringLiteral("sftpDirectoriesFirstCheck"));
    auto *maxDirectories =
        dialog.findChild<QSpinBox *>(QStringLiteral("sftpSearchMaxDirectoriesSpin"));
    auto *maxEntries =
        dialog.findChild<QSpinBox *>(QStringLiteral("sftpSearchMaxEntriesSpin"));
    auto *maxResults =
        dialog.findChild<QSpinBox *>(QStringLiteral("sftpSearchMaxResultsSpin"));
    auto *bookmarkList =
        dialog.findChild<QListWidget *>(QStringLiteral("sftpBookmarksList"));
    auto *removeBookmarks =
        dialog.findChild<QPushButton *>(QStringLiteral("sftpRemoveBookmarkButton"));
    QVERIFY(sortField);
    QVERIFY(sortAscending);
    QVERIFY(directoriesFirst);
    QVERIFY(maxDirectories);
    QVERIFY(maxEntries);
    QVERIFY(maxResults);
    QVERIFY(bookmarkList);
    QVERIFY(removeBookmarks);
    QCOMPARE(sortField->currentData().toString(), QStringLiteral("modified"));
    QCOMPARE(sortAscending->isChecked(), false);
    QCOMPARE(directoriesFirst->isChecked(), false);
    QCOMPARE(maxDirectories->value(), 123);
    QCOMPARE(maxEntries->value(), 4567);
    QCOMPARE(maxResults->value(), 89);
    QCOMPARE(bookmarkList->count(), 2);
    QCOMPARE(bookmarkList->item(0)->text(), QStringLiteral("/srv"));
    QVERIFY(!removeBookmarks->isEnabled());

    sortField->setCurrentIndex(sortField->findData(QStringLiteral("size")));
    sortAscending->setChecked(true);
    directoriesFirst->setChecked(true);
    maxDirectories->setValue(22);
    maxEntries->setValue(2222);
    maxResults->setValue(33);
    QCOMPARE(dialog.data().sftp.sortField, QStringLiteral("size"));
    QCOMPARE(dialog.data().sftp.sortAscending, true);
    QCOMPARE(dialog.data().sftp.directoriesFirst, true);
    QCOMPARE(dialog.data().sftp.searchMaxDirectories, 22);
    QCOMPARE(dialog.data().sftp.searchMaxEntries, 2222);
    QCOMPARE(dialog.data().sftp.searchMaxResults, 33);
    bookmarkList->setCurrentRow(0);
    QTRY_VERIFY(removeBookmarks->isEnabled());
    removeBookmarks->click();
    QCOMPARE(bookmarkList->count(), 1);
    QCOMPARE(dialog.data().sftp.bookmarks, QStringList{QStringLiteral("/var/log")});
    dialog.close();
}

QTEST_MAIN(TestShortcutBindings)
#include "test_shortcutbindings.moc"
