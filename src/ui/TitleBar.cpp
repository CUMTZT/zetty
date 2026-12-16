#include "ui/TitleBar.h"
#include "core/QtCompat.h"

#include "ui/IconButton.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"
#include "ui/ZTabBar.h"

#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>

namespace zerminal {

TitleBar::TitleBar(QWidget *parent)
    : QWidget(parent)
{
    setFixedHeight(46);
    setAttribute(Qt::WA_StyledBackground, false);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(10, 0, 10, 0);
    layout->setSpacing(4);

    tabBar_ = new ZTabBar(this);
    layout->addWidget(tabBar_);

    addTabButton_ = new IconButton(IconType::Plus, IconButton::Variant::TitleBar,
                                   QSize(30, 30), this);
    addTabButton_->setToolTip(QStringLiteral("新建本地终端 (%1)")
                                  .arg(shortcutTextFor(QStringLiteral("new-local"), shortcuts_)));
    addTabButton_->setAccessibleName(QStringLiteral("新建终端"));
    connect(addTabButton_, &QAbstractButton::clicked, this, &TitleBar::newTabRequested);
    layout->addWidget(addTabButton_);

    profilesButton_ = new QPushButton(QStringLiteral("连接"), this);
    profilesButton_->setObjectName(QStringLiteral("connections"));
    profilesButton_->setCursor(Qt::PointingHandCursor);
    profilesButton_->setFocusPolicy(Qt::NoFocus);
    profilesButton_->setIconSize(QSize(17, 17));
    profilesButton_->setFixedHeight(30);
    profilesButton_->setIcon(makeIcon(IconType::Server, theme().textSecondary));
    profilesButton_->setToolTip(QStringLiteral("配置与连接"));
    profilesButton_->setAccessibleName(QStringLiteral("配置与连接"));
    connect(profilesButton_, &QAbstractButton::clicked, this, &TitleBar::profilesRequested);


    // A dedicated (but invisible) drag region guarantees the frameless window
    // can still be moved when many tabs consume the strip.
    auto *dragArea = new QWidget(this);
    dragArea->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    dragArea->setMinimumWidth(12);
    dragArea->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    layout->addWidget(dragArea, 1);

    layout->addWidget(profilesButton_);
    settingsButton_ = new IconButton(IconType::Settings, IconButton::Variant::TitleBar,
                                     QSize(30, 30), this);
    settingsButton_->setToolTip(QStringLiteral("设置 (%1)")
                                    .arg(shortcutTextFor(QStringLiteral("settings"), shortcuts_)));
    settingsButton_->setAccessibleName(QStringLiteral("设置"));
    connect(settingsButton_, &QAbstractButton::clicked, this, &TitleBar::settingsRequested);
    layout->addWidget(settingsButton_);

#ifndef Q_OS_MACOS
    layout->addSpacing(6);

    minimizeButton_ = new IconButton(IconType::Minimize, IconButton::Variant::TitleBar,
                                     QSize(38, 30), this);
    minimizeButton_->setToolTip(QStringLiteral("最小化"));
    minimizeButton_->setAccessibleName(QStringLiteral("最小化"));
    connect(minimizeButton_, &QAbstractButton::clicked, this, &TitleBar::minimizeRequested);
    layout->addWidget(minimizeButton_);

    maximizeButton_ = new IconButton(IconType::Maximize, IconButton::Variant::TitleBar,
                                     QSize(38, 30), this);
    maximizeButton_->setToolTip(QStringLiteral("最大化"));
    maximizeButton_->setAccessibleName(QStringLiteral("最大化"));
    connect(maximizeButton_, &QAbstractButton::clicked, this, &TitleBar::maximizeToggleRequested);
    layout->addWidget(maximizeButton_);

    closeButton_ = new IconButton(IconType::WindowClose, IconButton::Variant::Close,
                                  QSize(38, 30), this);
    closeButton_->setToolTip(QStringLiteral("关闭"));
    closeButton_->setAccessibleName(QStringLiteral("关闭窗口"));
    connect(closeButton_, &QAbstractButton::clicked, this, &TitleBar::closeRequested);
    layout->addWidget(closeButton_);
#endif

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() {
                profilesButton_->setIcon(makeIcon(IconType::Server, theme().textSecondary));
                update();
            });
}

void TitleBar::setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts)
{
    shortcuts_ = shortcuts;
    if (addTabButton_)
        addTabButton_->setToolTip(QStringLiteral("新建本地终端 (%1)")
                                      .arg(shortcutTextFor(QStringLiteral("new-local"), shortcuts_)));
    if (settingsButton_)
        settingsButton_->setToolTip(QStringLiteral("设置 (%1)")
                                        .arg(shortcutTextFor(QStringLiteral("settings"), shortcuts_)));
}

void TitleBar::setMaximized(bool maximized)
{
#ifdef Q_OS_MACOS
    Q_UNUSED(maximized);
    // macOS uses the native titlebar traffic lights.
#else
    maximizeButton_->setIconType(maximized ? IconType::Restore : IconType::Maximize);
    maximizeButton_->setToolTip(maximized ? QStringLiteral("还原") : QStringLiteral("最大化"));
    maximizeButton_->setAccessibleName(maximized ? QStringLiteral("还原") : QStringLiteral("最大化"));
#endif
}

void TitleBar::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.fillRect(rect(), t.titleBarBg);
    painter.setPen(QPen(t.border, 1));
    painter.drawLine(0, height() - 1, width(), height() - 1);
}

void TitleBar::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        dragging_ = true;
        wasMaximized_ = window()->isMaximized();
        dragOffset_ = mouseGlobalPosition(event) - window()->frameGeometry().topLeft();
        pressGlobal_ = mouseGlobalPosition(event);
        if (window()->width() > 0) {
            pressFraction_ = (mouseGlobalPosition(event).x() - window()->frameGeometry().left())
                / static_cast<qreal>(window()->width());
        }
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TitleBar::mouseMoveEvent(QMouseEvent *event)
{
    if (!dragging_ || !(event->buttons() & Qt::LeftButton)) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    if ((mouseGlobalPosition(event) - pressGlobal_).manhattanLength() < 3)
        return;
    const QPoint global = mouseGlobalPosition(event);
    if (wasMaximized_) {
        QRect normal = window()->normalGeometry();
        if (normal.width() <= 0)
            normal = QRect(0, 0, 1180, 760);
        window()->showNormal();
        const int newX = global.x() - qRound(normal.width() * pressFraction_);
        const int newY = global.y() - dragOffset_.y();
        window()->move(newX, newY);
        dragOffset_ = global - window()->frameGeometry().topLeft();
        wasMaximized_ = false;
    } else {
        window()->move(global - dragOffset_);
    }
    event->accept();
}

void TitleBar::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        dragging_ = false;
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        dragging_ = false;
        emit maximizeToggleRequested();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

} // namespace zerminal
