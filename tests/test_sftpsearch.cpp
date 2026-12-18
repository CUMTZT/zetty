#include "core/SftpClient.h"
#include "ui/IconButton.h"
#include "ui/SftpPanel.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QtTest>

#include <memory>

using namespace zerminal;

class TestSftpSearch : public QObject {
    Q_OBJECT

private slots:
    void regexRecursiveSearch();
    void plainNonRecursiveSearch();
    void plainRecursiveSearch();
    void globWildcardSearch();
    void renameSelectedFile();
    void newDirectoryInlineEdit();
    void pathEntryNavigates();
    void moveViaPathEntry();
};

static QString writeFakeSftp(const QString &dir)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    program.write(R"(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /searchroot' ;;
    rename\ *) echo "$command" >> "$(dirname "$0")/rename.log" ;;
    mkdir\ *) echo "$command" >> "$(dirname "$0")/mkdir.log" ;;
    *searchroot/sub/deep*) cat <<'LIST'
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/sub/deep/alpha.md
LIST
        ;;
    *searchroot/sub*) cat <<'LIST'
drwxr-xr-x    2 user  staff    64 Dec 15 21:56 /searchroot/sub/deep
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/sub/alpha.log
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/sub/gamma.txt
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/sub/tool.py
LIST
        ;;
    *searchroot/.hidden-dir*) cat <<'LIST'
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/.hidden-dir/secret.txt
LIST
        ;;
    *searchroot*) cat <<'LIST'
drwxr-xr-x    2 user  staff    64 Dec 15 21:56 /searchroot/sub
drwxr-xr-x    2 user  staff    64 Dec 15 21:56 /searchroot/.hidden-dir
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/alpha.txt
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/.hidden.txt
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/beta.log
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/script.py
lrwxr-xr-x    1 user  staff    12 Dec 15 21:57 /searchroot/loop -> /searchroot
LIST
        ;;
    *) exit 1 ;;
esac
)");
    program.close();
    if (!program.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
        return QString();
    return path;
}

static SftpLaunchSpec makeLaunchSpec(const QString &program)
{
    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = program;
    return spec;
}

static QStringList resultNames(SftpPanel &panel)
{
    auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("sftpList"));
    QStringList names;
    if (!tree)
        return names;
    for (int i = 0; i < tree->topLevelItemCount(); ++i)
        names.append(tree->topLevelItem(i)->text(0));
    return names;
}

static IconButton *advancedSearchButton(SftpPanel &panel)
{
    for (IconButton *button : panel.findChildren<IconButton *>()) {
        if (button->accessibleName() == QStringLiteral("高级搜索"))
            return button;
    }
    return nullptr;
}

static IconButton *newDirectoryButton(SftpPanel &panel)
{
    for (IconButton *button : panel.findChildren<IconButton *>()) {
        if (button->accessibleName() == QStringLiteral("新建目录"))
            return button;
    }
    return nullptr;
}

static QWidget *crumbBarWidget(SftpPanel &panel)
{
    return panel.findChild<QWidget *>(QStringLiteral("sftpPath"));
}

static QPushButton *currentCrumbButton(SftpPanel &panel)
{
    QWidget *bar = crumbBarWidget(panel);
    if (!bar)
        return nullptr;
    for (QPushButton *button : bar->findChildren<QPushButton *>()) {
        if (button->objectName() == QLatin1String("sftpCrumb")
            && button->property("current").toBool()) {
            return button;
        }
    }
    return nullptr;
}

static QTreeWidgetItem *treeItemNamed(QTreeWidget *tree, const QString &name)
{
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        if (tree->topLevelItem(i)->text(0) == name)
            return tree->topLevelItem(i);
    }
    return nullptr;
}

static void scheduleTreeMenuAction(QTreeWidget *tree, QTreeWidgetItem *item,
                                   const QString &label, bool *triggered)
{
    QTimer::singleShot(0, [label, triggered]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            if (action->text() != label)
                continue;
            if (action->isEnabled())
                *triggered = true;
            action->trigger();
            menu->close();
            return;
        }
        menu->close();
    });
    tree->setCurrentItem(item);
    const QPoint pos = tree->visualItemRect(item).center();
    tree->customContextMenuRequested(pos);
}

static QPushButton *searchReturnButton(SftpPanel &panel)
{
    for (QPushButton *button : panel.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("返回目录")
            || button->text() == QStringLiteral("停止搜索")) {
            return button;
        }
    }
    return nullptr;
}

static void submitAdvancedSearch(SftpPanel &panel, const QString &pattern,
                                 bool useRegex, bool recursive)
{
    IconButton *searchButton = advancedSearchButton(panel);
    QVERIFY(searchButton);

    bool submitted = false;
    QTimer::singleShot(0, [&]() {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *edit = dialog->findChild<QLineEdit *>();
        if (!edit) {
            dialog->reject();
            return;
        }
        edit->setText(pattern);
        for (QCheckBox *box : dialog->findChildren<QCheckBox *>()) {
            if (box->text().contains(QStringLiteral("正则")))
                box->setChecked(useRegex);
            else if (box->text().contains(QStringLiteral("递归")))
                box->setChecked(recursive);
        }
        QPushButton *submit = nullptr;
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("搜索")) {
                submit = button;
                break;
            }
        }
        if (!submit) {
            dialog->reject();
            return;
        }
        submit->click();
        submitted = true;
    });

    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, []() {
        if (QWidget *modal = QApplication::activeModalWidget())
            modal->close();
    });
    guard.start(2000);
    searchButton->click();
    guard.stop();
    QVERIFY(submitted);
}

static void waitForSearchResult(SftpPanel &panel)
{
    QPushButton *back = searchReturnButton(panel);
    QVERIFY(back);
    QTRY_VERIFY(back->isVisible() && back->isEnabled()
                && back->text() == QStringLiteral("返回目录"));
}

static std::unique_ptr<SftpPanel> createPanel(const QString &program)
{
    auto panel = std::make_unique<SftpPanel>(makeLaunchSpec(program), SftpPromptHandler{});
    panel->resize(700, 520);
    panel->show();
    return panel;
}

void TestSftpSearch::regexRecursiveSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    QVERIFY(resultNames(*panel).contains(QStringLiteral(".hidden.txt")));
    QVERIFY(resultNames(*panel).contains(QStringLiteral(".hidden-dir")));

    submitAdvancedSearch(*panel, QStringLiteral("^alpha\\.(txt|log|md)$"), true, true);
    waitForSearchResult(*panel);

    const QStringList expected = {QStringLiteral("alpha.txt"), QStringLiteral("sub/alpha.log"),
                                  QStringLiteral("sub/deep/alpha.md")};
    QCOMPARE(resultNames(*panel), expected);
    panel->close();
}

void TestSftpSearch::plainNonRecursiveSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    submitAdvancedSearch(*panel, QStringLiteral("gamma"), false, false);
    waitForSearchResult(*panel);
    QVERIFY(resultNames(*panel).isEmpty());
    panel->close();
}

void TestSftpSearch::plainRecursiveSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    submitAdvancedSearch(*panel, QStringLiteral("gamma"), false, true);
    waitForSearchResult(*panel);

    const QStringList expected = {QStringLiteral("sub/gamma.txt")};
    QCOMPARE(resultNames(*panel), expected);
    panel->close();
}

void TestSftpSearch::globWildcardSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    submitAdvancedSearch(*panel, QStringLiteral("*.py"), true, true);
    waitForSearchResult(*panel);

    const QStringList expected = {QStringLiteral("script.py"), QStringLiteral("sub/tool.py")};
    QCOMPARE(resultNames(*panel), expected);
    panel->close();
}

void TestSftpSearch::renameSelectedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeWidget *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QTreeWidgetItem *target = nullptr;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        if (tree->topLevelItem(i)->text(0) == QStringLiteral("alpha.txt")) {
            target = tree->topLevelItem(i);
            break;
        }
    }
    QVERIFY(target);
    tree->setCurrentItem(target);

    bool submitted = false;
    QTimer::singleShot(0, [&]() {
        auto *editor = tree->findChild<QLineEdit *>();
        if (!editor)
            return;
        editor->setText(QStringLiteral("renamed.txt"));
        submitted = true;
        QTest::keyClick(editor, Qt::Key_Return);
    });
    QTest::keyClick(tree, Qt::Key_F2);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(tree->findChild<QLineEdit *>());
    QTRY_VERIFY(submitted);

    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/rename.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray command = log.readAll();
    QVERIFY(command.contains("/searchroot/alpha.txt"));
    QVERIFY(command.contains("/searchroot/renamed.txt"));
    panel->close();
}

void TestSftpSearch::newDirectoryInlineEdit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeWidget *>(QStringLiteral("sftpList"));
    IconButton *newDir = newDirectoryButton(*panel);
    QVERIFY(tree);
    QVERIFY(newDir);

    newDir->click();
    QVERIFY(!QApplication::activeModalWidget());
    QTRY_VERIFY(tree->findChild<QLineEdit *>() != nullptr);
    QTest::keyClick(tree->findChild<QLineEdit *>(), Qt::Key_Escape);
    QTRY_VERIFY(!tree->findChild<QLineEdit *>());
    QVERIFY(!resultNames(*panel).contains(QStringLiteral("新建目录")));

    newDir->click();
    QTRY_VERIFY(tree->findChild<QLineEdit *>() != nullptr);
    auto *editor = tree->findChild<QLineEdit *>();
    QVERIFY(editor);
    QCOMPARE(editor->text(), QStringLiteral("新建目录"));
    editor->setText(QStringLiteral("created-dir"));
    QTest::keyClick(editor, Qt::Key_Return);

    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/mkdir.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QVERIFY(log.readAll().contains("/searchroot/created-dir"));
    panel->close();
}

void TestSftpSearch::pathEntryNavigates()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    QWidget *crumbBar = crumbBarWidget(*panel);
    QVERIFY(crumbBar);
    QTest::mouseDClick(crumbBar, Qt::LeftButton, Qt::NoModifier,
                       QPoint(crumbBar->width() - 12, crumbBar->height() / 2));
    QVERIFY(!QApplication::activeModalWidget());
    auto *pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(pathEdit && pathEdit->isVisible());
    QCOMPARE(pathEdit->text(), QStringLiteral("/searchroot"));
    pathEdit->setText(QStringLiteral("/searchroot/sub"));
    QTest::keyClick(pathEdit, Qt::Key_Return);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("gamma.txt")));
    QVERIFY(!resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    QPushButton *currentCrumb = currentCrumbButton(*panel);
    QVERIFY(currentCrumb);
    QTest::mouseDClick(currentCrumb, Qt::LeftButton, Qt::NoModifier,
                       currentCrumb->rect().center());
    pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(pathEdit && pathEdit->isVisible());
    QCOMPARE(pathEdit->text(), QStringLiteral("/searchroot/sub"));
    pathEdit->setText(QStringLiteral(".."));
    QTest::keyClick(pathEdit, Qt::Key_Return);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    crumbBar = crumbBarWidget(*panel);
    QVERIFY(crumbBar);
    QTest::mouseDClick(crumbBar, Qt::LeftButton, Qt::NoModifier,
                       QPoint(crumbBar->width() - 12, crumbBar->height() / 2));
    pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(pathEdit && pathEdit->isVisible());
    auto *tree = panel->findChild<QTreeWidget *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QTreeWidgetItem *alpha = treeItemNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(alpha);
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                      tree->visualItemRect(alpha).center());
    QTRY_VERIFY(!pathEdit->isVisible());
    panel->close();
}

void TestSftpSearch::moveViaPathEntry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeWidget *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QTreeWidgetItem *item = treeItemNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(item);

    bool triggered = false;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, []() {
        if (auto *popup = QApplication::activePopupWidget())
            popup->close();
    });
    guard.start(2000);
    scheduleTreeMenuAction(tree, item, QStringLiteral("移动到…"), &triggered);
    QTRY_VERIFY(triggered);
    guard.stop();

    auto *prompt = panel->findChild<QLabel *>(QStringLiteral("sftpPathPrompt"));
    auto *pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(prompt);
    QTRY_VERIFY(pathEdit && pathEdit->isVisible());
    QCOMPARE(prompt->text(), QStringLiteral("移动到"));
    QCOMPARE(pathEdit->text(), QStringLiteral("/searchroot"));
    pathEdit->setText(QStringLiteral("/searchroot/sub"));
    QTest::keyClick(pathEdit, Qt::Key_Return);

    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/rename.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray command = log.readAll();
    QVERIFY(command.contains("/searchroot/alpha.txt"));
    QVERIFY(command.contains("/searchroot/sub/alpha.txt"));
    panel->close();
}

QTEST_MAIN(TestSftpSearch)
#include "test_sftpsearch.moc"
