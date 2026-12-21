#include "ui/ZDialog.h"
#include "core/QtCompat.h"

#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QShowEvent>
#include <QVBoxLayout>

namespace zerminal {

class DialogHeader : public QWidget {
public:
    DialogHeader(const QString &title, QWidget *dialog, QWidget *parent = nullptr)
        : QWidget(parent)
        , dialog_(dialog)
    {
        setFixedHeight(48);
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(22, 10, 10, 4);
        layout->setSpacing(8);
        title_ = new QLabel(title, this);
        title_->setProperty("role", "dialogTitle");
        layout->addWidget(title_);
        layout->addStretch(1);
        close_ = new IconButton(IconType::Close, IconButton::Variant::Normal,
                                QSize(30, 30), this);
        close_->setToolTip(QStringLiteral("关闭"));
        close_->setAccessibleName(QStringLiteral("关闭对话框"));
        layout->addWidget(close_);
    }

    void setTitle(const QString &title) { title_->setText(title); }
    QAbstractButton *closeButton() const { return close_; }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            dragging_ = true;
            offset_ = mouseGlobalPosition(event) - dialog_->window()->frameGeometry().topLeft();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (dragging_ && (event->buttons() & Qt::LeftButton)) {
            dialog_->window()->move(mouseGlobalPosition(event) - offset_);
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        dragging_ = false;
        QWidget::mouseReleaseEvent(event);
    }

private:
    QWidget *dialog_ = nullptr;
    QLabel *title_ = nullptr;
    IconButton *close_ = nullptr;
    bool dragging_ = false;
    QPoint offset_;
};

namespace {

class MessageDialog : public ZDialog {
public:
    MessageDialog(const QString &title, const QString &message, bool confirmation,
                  const QString &acceptText, QWidget *anchor)
        : ZDialog(title, nullptr)
    {
        setCenterAnchor(anchor);
        constexpr int kDialogWidth = 440;
        constexpr int kBodyHorizontalMargins = 24 * 2;
        constexpr int kFrameBorders = 1 * 2;
        constexpr int kLabelWidth = kDialogWidth - kBodyHorizontalMargins - kFrameBorders;
        setFixedWidth(kDialogWidth);
        auto *label = new QLabel(message, this);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        // QDialog does not always propagate QLabel's heightForWidth through
        // the body layout, which clips the last wrapped line of long errors.
        label->ensurePolished();
        label->setFixedWidth(kLabelWidth);
        label->setMinimumHeight(label->heightForWidth(kLabelWidth));
        bodyLayout()->addWidget(label);

        auto *accept = new QPushButton(acceptText, this);
        accept->setProperty("role", "primarySmall");
        accept->setAutoDefault(false);
        accept->setDefault(!confirmation);
        footerLayout()->addStretch(1);
        if (confirmation) {
            auto *cancel = new QPushButton(QStringLiteral("取消"), this);
            cancel->setProperty("role", "small");
            cancel->setAutoDefault(false);
            cancel->setDefault(true);
            footerLayout()->addWidget(cancel);
            connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        }
        footerLayout()->addWidget(accept);
        connect(accept, &QPushButton::clicked, this, &QDialog::accept);
    }
};

} // namespace

ZDialog::ZDialog(const QString &title, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(title);
#ifdef Q_OS_MACOS
    setWindowFlags(Qt::Dialog | Qt::WindowTitleHint | Qt::WindowSystemMenuHint
                   | Qt::WindowCloseButtonHint);
#else
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
#endif
    setWindowModality(Qt::ApplicationModal);
    setModal(true);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    frame_ = new QWidget(this);
    frame_->setObjectName(QStringLiteral("dialogFrame"));
#ifdef Q_OS_MACOS
    // The native window frame already provides the outer chrome.
    frame_->setStyleSheet(QStringLiteral("QWidget#dialogFrame { border: none; }"));
#endif
    auto *frameLayout = new QVBoxLayout(frame_);
    frameLayout->setContentsMargins(1, 1, 1, 1);
    frameLayout->setSpacing(0);

    header_ = new DialogHeader(title, this, frame_);
    frameLayout->addWidget(header_);
#ifdef Q_OS_MACOS
    // Native macOS dialogs already have a titlebar and close control.  Keep
    // the custom header for the other platforms, where the dialog is frameless.
    header_->hide();
#endif

    auto *body = new QWidget(frame_);
    bodyLayout_ = new QVBoxLayout(body);
    bodyLayout_->setContentsMargins(24, 20, 24, 20);
    bodyLayout_->setSpacing(12);
    frameLayout->addWidget(body, 1);

    auto *footer = new QWidget(frame_);
    footer->setObjectName(QStringLiteral("dialogFooter"));
    footerLayout_ = new QHBoxLayout(footer);
    footerLayout_->setContentsMargins(24, 14, 24, 14);
    footerLayout_->setSpacing(8);
    frameLayout->addWidget(footer);
    root->addWidget(frame_, 1);

    connect(header_->closeButton(), &QAbstractButton::clicked, this, &QDialog::reject);
}

void ZDialog::setDialogTitle(const QString &title)
{
    setWindowTitle(title);
    if (header_)
        header_->setTitle(title);
}

void ZDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    if (!centered_) {
        centered_ = true;
        QWidget *p = centerAnchor_ ? centerAnchor_.data() : parentWidget();
        QRect target;
        if (p && p->isVisible()) {
            const QRect pg = p->window()->frameGeometry();
            target = QRect(pg.center().x() - width() / 2, pg.center().y() - height() / 2,
                           width(), height());
        } else if (QScreen *screen = QGuiApplication::primaryScreen()) {
            target = QRect(0, 0, width(), height());
            target.moveCenter(screen->availableGeometry().center());
        }
        if (target.isValid()) {
            if (QScreen *screen = QGuiApplication::screenAt(target.center()))
                target = target.intersected(screen->availableGeometry());
            move(target.topLeft());
        }
    }
}

bool ZDialog::confirm(QWidget *parent, const QString &title, const QString &message,
                      const QString &acceptText)
{
    MessageDialog dialog(title, message, true, acceptText, parent);
    return dialog.exec() == QDialog::Accepted;
}

void ZDialog::information(QWidget *parent, const QString &title, const QString &message)
{
    MessageDialog dialog(title, message, false, QStringLiteral("关闭"), parent);
    dialog.exec();
}

void ZDialog::warning(QWidget *parent, const QString &title, const QString &message)
{
    MessageDialog dialog(title, message, false, QStringLiteral("关闭"), parent);
    dialog.exec();
}

void ZDialog::about(QWidget *parent, const QString &title, const QString &message)
{
    MessageDialog dialog(title, message, false, QStringLiteral("关闭"), parent);
    dialog.exec();
}

} // namespace zerminal
