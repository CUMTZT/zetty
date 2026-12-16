#include "ui/MainWindow.h"
#include "ui/HomePage.h"
#include "ui/IconButton.h"

#include <QPushButton>
#include <QSplitter>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestSplitPane : public QObject {
    Q_OBJECT

private slots:
    void alternatingSplitAndClose();
    void closeDuringDrag();
};

static IconButton *buttonFor(Pane *pane, IconType type)
{
    for (auto *button : pane->findChildren<IconButton *>()) {
        if (button->iconType() == type)
            return button;
    }
    return nullptr;
}

void TestSplitPane::alternatingSplitAndClose()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    MainWindow window(dir.path(), config, {}, false);
    window.show();
    auto *home = window.findChild<HomePage *>();
    QVERIFY(home);
    QPushButton *newTerminal = nullptr;
    for (QPushButton *button : home->findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("新建本地终端")) {
            newTerminal = button;
            break;
        }
    }
    QVERIFY(newTerminal);
    newTerminal->click();
    QTRY_VERIFY(window.findChild<TabPage *>());
    auto *page = window.findChild<TabPage *>();
    Pane *original = page->activePane();
    QVERIFY(original);
    for (int i = 0; i < 16; ++i) {
        auto *split = buttonFor(original, i % 2 ? IconType::SplitDown : IconType::SplitRight);
        QVERIFY(split);
        split->click();
        QCOMPARE(page->panes().size(), 2);
        QPointer<Pane> added = page->activePane();
        QVERIFY(added && added != original);
        QVERIFY(added->view()->isSessionActive());
        auto *close = buttonFor(added, IconType::Close);
        QVERIFY(close);
        close->click();
        QCOMPARE(page->activePane(), original);
        QCOMPARE(original->parentWidget(), static_cast<QWidget *>(page));
        QVERIFY(!page->layoutState().isSplit);
        QTRY_VERIFY(added.isNull());
    }
    QVERIFY(original->view()->isSessionActive());
    window.close();
}

void TestSplitPane::closeDuringDrag()
{
    auto *left = new Pane(SessionRequest::local());
    TabPage page(left);
    page.resize(960, 600);
    page.show();
    auto *right = new Pane(SessionRequest::local());
    auto *below = new Pane(SessionRequest::local());
    page.insertPane(left, right, Qt::Horizontal);
    page.insertPane(right, below, Qt::Vertical);
    const QPoint drop = below->mapToGlobal(QPoint(4, 30));
    left->paneDragStarted(left, drop);
    page.closePane(below);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    left->paneDragFinished(left, drop);
    QCOMPARE(page.panes().size(), 2);
    QCOMPARE(right->parentWidget(), left->parentWidget());
    const auto tree = page.layoutState();
    QVERIFY(tree.isSplit);
    QCOMPARE(tree.orientation, Qt::Horizontal);
    QCOMPARE(tree.children.size(), 2);
}

QTEST_MAIN(TestSplitPane)
#include "test_splitpane.moc"
