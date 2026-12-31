#include "ui/Theme.h"
#include "ui/ZDialog.h"

#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtTest>

using namespace zetty;

class TestZDialog : public QObject {
    Q_OBJECT

private slots:
    void longMessageFitsWrappedText();
    void inputWheelGuardBlocksClosedComboAndUnfocusedSpin();
};

void TestZDialog::longMessageFitsWrappedText()
{
    const QString message =
        QStringLiteral("跳板机 Ecs（root@47.94.215.223:12022）\n\n"
                       "目标主机 · Ecs: SSH 握手失败: Unable to exchange encryption keys, "
                       "no matching key exchange method found");
    bool found = false;
    int actualHeight = 0;
    int requiredHeight = 0;
    int labelWidth = 0;
    QTimer::singleShot(0, [&]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        for (QLabel *label : modal->findChildren<QLabel *>()) {
            if (label->text() != message)
                continue;
            found = true;
            actualHeight = label->height();
            requiredHeight = label->heightForWidth(label->width());
            labelWidth = label->width();
            break;
        }
        modal->close();
    });
    ZDialog::warning(nullptr, QStringLiteral("连接失败"), message);
    QVERIFY(found);
    QVERIFY2(actualHeight >= requiredHeight,
             qPrintable(QStringLiteral("label height %1 < required %2 (width %3)")
                            .arg(actualHeight)
                            .arg(requiredHeight)
                            .arg(labelWidth)));
}

void TestZDialog::inputWheelGuardBlocksClosedComboAndUnfocusedSpin()
{
    installInputWheelGuard(QCoreApplication::instance());

    QScrollArea scroll;
    scroll.resize(320, 140);
    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    auto *combo = new QComboBox(content);
    combo->addItems({QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")});
    combo->setCurrentIndex(1);
    auto *spin = new QSpinBox(content);
    spin->setRange(0, 100);
    spin->setValue(50);
    layout->addWidget(combo);
    layout->addWidget(spin);
    layout->addSpacing(500);
    scroll.setWidget(content);
    scroll.setWidgetResizable(true);
    scroll.show();
    QVERIFY(QTest::qWaitForWindowExposed(&scroll));
    QApplication::processEvents();

    auto sendWheel = [](QWidget *target, int deltaY) {
        const QPoint local(target->width() / 2, target->height() / 2);
        const QPointF global = target->mapToGlobal(local);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QWheelEvent ev(local, global, QPoint(0, 0), QPoint(0, deltaY),
                       Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
#else
        QWheelEvent ev(local, global, QPoint(0, 0), QPoint(0, deltaY),
                       deltaY, Qt::Vertical, Qt::NoButton, Qt::NoModifier);
#endif
        QApplication::sendEvent(target, &ev);
    };

    // Scrolling on a closed QComboBox (even when focused) must not change its index
    // and must scroll the enclosing QScrollArea instead.
    const int beforeScroll = scroll.verticalScrollBar()->value();
    combo->setFocus();
    QApplication::processEvents();
    sendWheel(combo, -120);
    QApplication::processEvents();
    QCOMPARE(combo->currentIndex(), 1);
    QVERIFY(scroll.verticalScrollBar()->value() > beforeScroll);

    // Scrolling on an unfocused QSpinBox must not change its value.
    combo->setFocus();
    QApplication::processEvents();
    const int beforeSpinScroll = scroll.verticalScrollBar()->value();
    sendWheel(spin, -120);
    QApplication::processEvents();
    QCOMPARE(spin->value(), 50);
    QVERIFY(scroll.verticalScrollBar()->value() > beforeSpinScroll);

    // Scrolling on a QSpinBox (even when focused, or on its internal line edit)
    // must never change its value and must scroll the enclosing QScrollArea instead.
    spin->setFocus();
    QApplication::processEvents();
    const int beforeFocusedSpinScroll = scroll.verticalScrollBar()->value();
    sendWheel(spin, 120);
    QApplication::processEvents();
    QCOMPARE(spin->value(), 50);
    QVERIFY(scroll.verticalScrollBar()->value() < beforeFocusedSpinScroll);

    auto *spinEdit = spin->findChild<QLineEdit *>();
    QVERIFY(spinEdit);
    const int beforeSpinEditScroll = scroll.verticalScrollBar()->value();
    sendWheel(spinEdit, -120);
    QApplication::processEvents();
    QCOMPARE(spin->value(), 50);
    QVERIFY(scroll.verticalScrollBar()->value() > beforeSpinEditScroll);
}

QTEST_MAIN(TestZDialog)
#include "test_zdialog.moc"
