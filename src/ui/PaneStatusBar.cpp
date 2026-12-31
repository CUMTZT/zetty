#include "ui/PaneStatusBar.h"
#include "core/QtCompat.h"

#include "ui/IconButton.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QHBoxLayout>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEnterEvent>
#endif
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStyle>

namespace zetty {

namespace {

QColor blend(const QColor &a, const QColor &b, qreal amount)
{
    QColor result;
    result.setRedF(a.redF() * (1.0 - amount) + b.redF() * amount);
    result.setGreenF(a.greenF() * (1.0 - amount) + b.greenF() * amount);
    result.setBlueF(a.blueF() * (1.0 - amount) + b.blueF() * amount);
    return result;
}

} // namespace

class PaneDragHandle : public QWidget {
    Q_OBJECT

public:
    explicit PaneDragHandle(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setFixedSize(18, 26);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::SizeAllCursor);
        setToolTip(QCoreApplication::translate("zetty", "拖动以调整分屏（拖到其他窗格的上/下/左/右边缘）"));
        setAccessibleName(QCoreApplication::translate("zetty", "拖动以调整分屏"));
    }

signals:
    void pressed();
    void dragStarted(const QPoint &globalPos);
    void dragMoved(const QPoint &globalPos);
    void dragFinished(const QPoint &globalPos);

protected:
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    void enterEvent(QEnterEvent *event) override
#else
    void enterEvent(QEvent *event) override
#endif
    {
        update();
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        update();
        QWidget::leaveEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) {
            QWidget::mousePressEvent(event);
            return;
        }
        pressed_ = true;
        dragging_ = false;
        pressPos_ = mouseGlobalPosition(event);
        emit pressed();
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!pressed_)
            return;
        if (!dragging_) {
            if ((mouseGlobalPosition(event) - pressPos_).manhattanLength()
                < QApplication::startDragDistance()) {
                return;
            }
            dragging_ = true;
            emit dragStarted(mouseGlobalPosition(event));
        }
        emit dragMoved(mouseGlobalPosition(event));
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (!pressed_) {
            QWidget::mouseReleaseEvent(event);
            return;
        }
        if (dragging_) {
            emit dragFinished(mouseGlobalPosition(event));
        }
        pressed_ = false;
        dragging_ = false;
        event->accept();
    }

    void paintEvent(QPaintEvent *) override
    {
        const Theme &t = theme();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        painter.setBrush(underMouse() ? t.textSecondary : t.textMuted);
        const qreal cy = height() / 2.0;
        for (int column = 0; column < 2; ++column) {
            const qreal x = width() / 2.0 + (column == 0 ? -3.0 : 3.0);
            for (int row = -1; row <= 1; ++row)
                painter.drawEllipse(QPointF(x, cy + row * 6.0), 1.15, 1.15);
        }
    }

private:
    bool pressed_ = false;
    bool dragging_ = false;
    QPoint pressPos_;
};

PaneStatusBar::PaneStatusBar(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("paneStatusBar"));
    setFixedHeight(34);
    setAttribute(Qt::WA_Hover, false);
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(6, 3, 8, 3);
    layout->setSpacing(1);
    layout->addStretch(1);
    dragHandle_ = new PaneDragHandle(this);
    dragHandle_->hide();
    layout->insertWidget(0, dragHandle_);
    reconnect_ = new IconButton(IconType::Reconnect, IconButton::Variant::Normal,
                                QSize(28, 28), this);
    reconnect_->setToolTip(QCoreApplication::translate("zetty", "重新连接当前会话"));
    reconnect_->setAccessibleName(QCoreApplication::translate("zetty", "重新连接"));
    layout->addWidget(reconnect_);
    openFolder_ = new IconButton(IconType::FolderOpen, IconButton::Variant::Normal,
                                QSize(28, 28), this);
    openFolder_->setObjectName(QStringLiteral("paneOpenFolderButton"));
    openFolder_->setFocusPolicy(Qt::NoFocus);
    openFolder_->setCursor(Qt::PointingHandCursor);
    openFolder_->setToolTip(QCoreApplication::translate("zetty", "在文件管理器中打开当前目录"));
    openFolder_->setAccessibleName(QCoreApplication::translate("zetty", "在文件管理器中打开当前目录"));
    openFolder_->hide();
    layout->addWidget(openFolder_);
    sftp_ = new QPushButton(this);
    sftp_->setObjectName(QStringLiteral("paneSftpButton"));
    sftp_->setFlat(true);
    sftp_->setText(QStringLiteral("SFTP"));
    sftp_->setIcon(makeIcon(IconType::FolderOpen, theme().textSecondary, 16));
    sftp_->setIconSize(QSize(16, 16));
    sftp_->setFixedHeight(24);
    sftp_->setCursor(Qt::PointingHandCursor);
    sftp_->setFocusPolicy(Qt::NoFocus);
    sftp_->setToolTip(QCoreApplication::translate("zetty", "SFTP 文件传输"));
    sftp_->setAccessibleName(QCoreApplication::translate("zetty", "SFTP 文件传输"));
    sftp_->hide();
    layout->addWidget(sftp_);
    splitRight_ = new IconButton(IconType::SplitRight, IconButton::Variant::Normal,
                                 QSize(28, 28), this);
    splitRight_->setToolTip(QCoreApplication::translate("zetty", "向右分割 (%1)")
                                .arg(shortcutTextFor(QStringLiteral("split-right"), shortcuts_)));
    splitRight_->setAccessibleName(QCoreApplication::translate("zetty", "向右分割"));
    layout->addWidget(splitRight_);
    splitDown_ = new IconButton(IconType::SplitDown, IconButton::Variant::Normal,
                                QSize(28, 28), this);
    splitDown_->setToolTip(QCoreApplication::translate("zetty", "向下分割 (%1)")
                               .arg(shortcutTextFor(QStringLiteral("split-down"), shortcuts_)));
    splitDown_->setAccessibleName(QCoreApplication::translate("zetty", "向下分割"));
    layout->addWidget(splitDown_);
    maximize_ = new IconButton(IconType::Maximize, IconButton::Variant::Normal,
                               QSize(28, 28), this);
    maximize_->setToolTip(QCoreApplication::translate("zetty", "最大化窗格"));
    maximize_->setAccessibleName(QCoreApplication::translate("zetty", "最大化窗格"));
    maximize_->hide();
    layout->addWidget(maximize_);
    close_ = new IconButton(IconType::Close, IconButton::Variant::Normal,
                            QSize(28, 28), this);
    close_->setToolTip(QCoreApplication::translate("zetty", "关闭窗格 (%1)")
                           .arg(shortcutTextFor(QStringLiteral("close-pane"), shortcuts_)));
    close_->setAccessibleName(QCoreApplication::translate("zetty", "关闭窗格"));
    close_->hide();
    layout->addWidget(close_);

    connect(dragHandle_, &PaneDragHandle::pressed, this,
            [this]() { emit activated(); });
    connect(dragHandle_, &PaneDragHandle::dragStarted, this,
            [this](const QPoint &globalPos) { emit dragStarted(globalPos); });
    connect(dragHandle_, &PaneDragHandle::dragMoved, this,
            [this](const QPoint &globalPos) { emit dragMoved(globalPos); });
    connect(dragHandle_, &PaneDragHandle::dragFinished, this,
            [this](const QPoint &globalPos) { emit dragFinished(globalPos); });
    connect(reconnect_, &QAbstractButton::clicked, this,
            [this]() { emit reconnectRequested(); });
    connect(openFolder_, &QAbstractButton::clicked, this,
            [this]() { emit openFolderRequested(); });
    connect(sftp_, &QPushButton::clicked, this,
            [this]() { emit sftpRequested(); });
    connect(splitRight_, &QAbstractButton::clicked, this,
            [this]() { emit splitRightRequested(); });
    connect(splitDown_, &QAbstractButton::clicked, this,
            [this]() { emit splitDownRequested(); });
    connect(maximize_, &QAbstractButton::clicked, this,
            [this]() { emit maximizeRequested(); });
    connect(close_, &QAbstractButton::clicked, this, [this]() { emit closeRequested(); });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() {
                sftp_->setIcon(makeIcon(IconType::FolderOpen, theme().textSecondary, 16));
                dragHandle_->update();
                update();
            });
}

void PaneStatusBar::setGridSize(int cols, int rows)
{
    grid_ = QStringLiteral("%1 × %2").arg(cols).arg(rows);
    update();
}

void PaneStatusBar::setSftpOpen(bool open)
{
    sftp_->setProperty("panelOpen", open);
    sftp_->style()->unpolish(sftp_);
    sftp_->style()->polish(sftp_);
    sftp_->update();
}

void PaneStatusBar::setBadge(const QString &badge)
{
    badge_ = badge;
    update();
}

void PaneStatusBar::setStatus(TabInfo::Status status)
{
    status_ = status;
    update();
}

void PaneStatusBar::setActive(bool active)
{
    active_ = active;
    update();
}

void PaneStatusBar::setFramed(bool framed)
{
    if (framed_ == framed)
        return;
    framed_ = framed;
    close_->setVisible(framed);
    update();
}

void PaneStatusBar::setConnectionLabel(const QString &label)
{
    label_ = label;
    update();
}

void PaneStatusBar::setSftpAvailable(bool available)
{
    sftp_->setVisible(available);
    update();
}

void PaneStatusBar::setOpenFolderAvailable(bool available)
{
    openFolder_->setVisible(available);
    update();
}

void PaneStatusBar::setOpenFolderEnabled(bool enabled)
{
    openFolder_->setEnabled(enabled);
}

void PaneStatusBar::setDragHandleVisible(bool visible)
{
    dragHandle_->setVisible(visible);
    dragHandle_->update();
    update();
}

void PaneStatusBar::setMaximizeVisible(bool visible)
{
    maximize_->setVisible(visible);
    update();
}

void PaneStatusBar::setMaximized(bool maximized)
{
    if (maximized_ == maximized)
        return;
    maximized_ = maximized;
    maximize_->setIconType(maximized ? IconType::Restore : IconType::Maximize);
    updateMaximizeTooltip();
}

void PaneStatusBar::updateMaximizeTooltip()
{
    const QString label =
        maximized_ ? QCoreApplication::translate("zetty", "还原窗格") : QCoreApplication::translate("zetty", "最大化窗格");
    const QString shortcut =
        shortcutTextFor(QStringLiteral("toggle-maximize-pane"), shortcuts_);
    maximize_->setToolTip(shortcut.isEmpty()
                              ? label
                              : QStringLiteral("%1 (%2)").arg(label, shortcut));
    maximize_->setAccessibleName(label);
}

void PaneStatusBar::setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts)
{
    shortcuts_ = shortcuts;
    if (splitRight_)
        splitRight_->setToolTip(QCoreApplication::translate("zetty", "向右分割 (%1)")
                                    .arg(shortcutTextFor(QStringLiteral("split-right"), shortcuts_)));
    if (splitDown_)
        splitDown_->setToolTip(QCoreApplication::translate("zetty", "向下分割 (%1)")
                                   .arg(shortcutTextFor(QStringLiteral("split-down"), shortcuts_)));
    if (close_)
        close_->setToolTip(QCoreApplication::translate("zetty", "关闭窗格 (%1)")
                               .arg(shortcutTextFor(QStringLiteral("close-pane"), shortcuts_)));
    if (maximize_)
        updateMaximizeTooltip();
}

void PaneStatusBar::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        emit activated();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void PaneStatusBar::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QColor background = t.headerBg;
    if (framed_ && active_)
        background = blend(t.headerBg, t.textPrimary, t.light ? 0.03 : 0.06);
    painter.fillRect(rect(), background);
    const qreal dotX = dragHandle_->isVisible() ? dragHandle_->geometry().right() + 12 : 19;
    QColor dotColor = t.textMuted;
    if (status_ == TabInfo::Status::Running)
        dotColor = t.success;
    else if (status_ == TabInfo::Status::Starting)
        dotColor = t.warning;
    else if (status_ == TabInfo::Status::Unknown)
        dotColor = t.textMuted;
    else if (status_ == TabInfo::Status::Exited)
        dotColor = t.danger;
    painter.setPen(Qt::NoPen);
    painter.setBrush(dotColor);
    painter.drawEllipse(QPointF(dotX, height() / 2.0), 3.2, 3.2);

    const qreal left = dotX + 11;
    qreal right = reconnect_->x() - 10;
    if (right <= left)
        return;
    QFont mono(QStringLiteral("JetBrains Mono"));
    mono.setPixelSize(12);
    painter.setFont(mono);
    const QFontMetricsF metrics(mono);
    const qreal gridWidth = metrics.horizontalAdvance(grid_);
    if (!grid_.isEmpty() && right - left > gridWidth + 180) {
        painter.setPen(t.textMuted);
        painter.drawText(QRectF(right - gridWidth, 0, gridWidth, height()),
                         Qt::AlignVCenter | Qt::AlignRight, grid_);
        right -= gridWidth + 16;
    }
    const qreal badgeWidth = QFontMetricsF(uiFont(11)).horizontalAdvance(badge_);
    const bool showBadge = !badge_.isEmpty() && right - left > badgeWidth + 105;
    const qreal available = right - left - (showBadge ? badgeWidth + 16 : 0);
    const QString label = metrics.elidedText(label_, Qt::ElideMiddle, available);
    painter.setPen(active_ ? (framed_ ? t.textPrimary : t.textSecondary)
                           : t.textMuted);
    painter.drawText(QRectF(left, 0, available, height()),
                     Qt::AlignVCenter | Qt::AlignLeft, label);
    if (showBadge) {
        painter.setFont(uiFont(11));
        painter.setPen(t.textMuted);
        painter.drawText(QRectF(left + metrics.horizontalAdvance(label) + 14, 0,
                                badgeWidth + 2, height()),
                         Qt::AlignVCenter | Qt::AlignLeft, badge_);
    }
}

} // namespace zetty

#include "PaneStatusBar.moc"
