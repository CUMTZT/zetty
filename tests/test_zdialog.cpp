#include "ui/ZDialog.h"

#include <QApplication>
#include <QLabel>
#include <QTimer>
#include <QtTest>

using namespace zerminal;

class TestZDialog : public QObject {
    Q_OBJECT

private slots:
    void longMessageFitsWrappedText();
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

QTEST_MAIN(TestZDialog)
#include "test_zdialog.moc"
