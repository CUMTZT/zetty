#include "ui/TitleBar.h"
#include "core/QtCompat.h"

#include "ui/IconButton.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"
#include "ui/ZTabBar.h"

#ifdef Q_OS_WIN
#include "core/Wsl.h"
#include <QMenu>
#endif
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QCoreApplication>

namespace zetty {

TitleBar::TitleBar(QWidget *parent)
    : QWidget(parent)
{
    setFixedHeight(36);
    setAttribute(Qt::WA_StyledBackground, false);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

#ifdef Q_OS_MACOS
    // Leave room for the native traffic lights above the custom tab strip.
    layout->addSpacing(72);
#endif

    profilesButton_ = new IconButton(IconType::Connections, IconButton::Variant::TitleBar,
                                     QSize(30, 30), this);
    profilesButton_->setObjectName(QStringLiteral("connections"));
    profilesButton_->setToolTip(QCoreApplication::translate("zetty", "配置与连接"));
    profilesButton_->setAccessibleName(QCoreApplication::translate("zetty", "配置与连接"));
    connect(profilesButton_, &QAbstractButton::clicked, this, &TitleBar::profilesRequested);
    layout->addWidget(profilesButton_);

    tabBarLeadSpacer_ = new QWidget(this);
    tabBarLeadSpacer_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    tabBarLeadSpacer_->setFixedWidth(0);
    layout->addWidget(tabBarLeadSpacer_);

    tabBar_ = new ZTabBar(this);
    layout->addWidget(tabBar_);

    addTabButton_ = new IconButton(IconType::Plus, IconButton::Variant::TitleBar,
                                   QSize(30, 30), this);
    addTabButton_->setToolTip(QCoreApplication::translate("zetty", "新建本地终端 (%1)")
                                  .arg(shortcutTextFor(QStringLiteral("new-local"), shortcuts_)));
    addTabButton_->setAccessibleName(QCoreApplication::translate("zetty", "新建终端"));
    connect(addTabButton_, &QAbstractButton::clicked, this, &TitleBar::newTabRequested);
    layout->addWidget(addTabButton_);

#ifdef Q_OS_WIN
    auto *environments = new IconButton(IconType::ChevronDown, IconButton::Variant::TitleBar,
                                        QSize(22, 30), this);
    environments->setObjectName(QStringLiteral("localEnvironmentButton"));
    environments->setToolTip(QCoreApplication::translate("zetty", "选择 Windows Shell 或 WSL 发行版"));
    environments->setAccessibleName(QCoreApplication::translate("zetty", "选择终端环境"));
    layout->addWidget(environments);
    auto *menu = new QMenu(environments);
    menu->setObjectName(QStringLiteral("localEnvironmentMenu"));
    connect(environments, &QAbstractButton::clicked, this, [environments, menu]() {
        menu->clear();
        menu->addAction(QStringLiteral("Windows Shell"))->setData(QString());
        menu->addSeparator();
        const QStringList names = Wsl::distributions();
        if (names.isEmpty())
            menu->addAction(QCoreApplication::translate("zetty", "未检测到 WSL 发行版"))->setEnabled(false);
        for (const QString &name : names) {
            QString label = QStringLiteral("WSL · %1").arg(name);
            label.replace(QLatin1Char('&'), QStringLiteral("&&"));
            menu->addAction(label)->setData(name);
        }
        menu->popup(environments->mapToGlobal(QPoint(0, environments->height())));
    });
    connect(menu, &QMenu::triggered, this, [this](QAction *action) {
        emit localEnvironmentRequested(action->data().toString());
    });
#endif

    // A dedicated (but invisible) drag region guarantees the frameless window
    // can still be moved when many tabs consume the strip.
    auto *dragArea = new QWidget(this);
    dragArea->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    dragArea->setMinimumWidth(12);
    dragArea->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    layout->addWidget(dragArea, 1);

    settingsButton_ = new IconButton(IconType::Settings, IconButton::Variant::TitleBar,
                                     QSize(30, 30), this);
    settingsButton_->setToolTip(QCoreApplication::translate("zetty", "设置 (%1)")
                                    .arg(shortcutTextFor(QStringLiteral("settings"), shortcuts_)));
    settingsButton_->setAccessibleName(QCoreApplication::translate("zetty", "设置"));
    connect(settingsButton_, &QAbstractButton::clicked, this, &TitleBar::settingsRequested);
    layout->addWidget(settingsButton_);

#ifndef Q_OS_MACOS
    layout->addSpacing(6);

    minimizeButton_ = new IconButton(IconType::Minimize, IconButton::Variant::TitleBar,
                                     QSize(38, 30), this);
    minimizeButton_->setToolTip(QCoreApplication::translate("zetty", "最小化"));
    minimizeButton_->setAccessibleName(QCoreApplication::translate("zetty", "最小化"));
    connect(minimizeButton_, &QAbstractButton::clicked, this, &TitleBar::minimizeRequested);
    layout->addWidget(minimizeButton_);

    maximizeButton_ = new IconButton(IconType::Maximize, IconButton::Variant::TitleBar,
                                     QSize(38, 30), this);
    maximizeButton_->setToolTip(QCoreApplication::translate("zetty", "最大化"));
    maximizeButton_->setAccessibleName(QCoreApplication::translate("zetty", "最大化"));
    connect(maximizeButton_, &QAbstractButton::clicked, this, &TitleBar::maximizeToggleRequested);
    layout->addWidget(maximizeButton_);

    closeButton_ = new IconButton(IconType::WindowClose, IconButton::Variant::Close,
                                  QSize(38, 30), this);
    closeButton_->setToolTip(QCoreApplication::translate("zetty", "关闭"));
    closeButton_->setAccessibleName(QCoreApplication::translate("zetty", "关闭窗口"));
    connect(closeButton_, &QAbstractButton::clicked, this, &TitleBar::closeRequested);
    layout->addWidget(closeButton_);
#endif

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() {
                update();
            });
}

void TitleBar::setHostTreeOpen(bool open)
{
    if (profilesButton_)
        profilesButton_->setActive(open);
}

void TitleBar::setTabBarLeftX(int x)
{
    if (!tabBarLeadSpacer_)
        return;
#ifdef Q_OS_MACOS
    const int fallbackBase = 102;
#else
    const int fallbackBase = 30;
#endif
    const int baseX = (profilesButton_ && profilesButton_->width() > 0)
        ? (profilesButton_->x() + profilesButton_->width())
        : fallbackBase;
    const int spacerWidth = x > 0 ? qMax(0, x - baseX) : 0;
    if (tabBar_)
        tabBar_->setLeadingSeparatorVisible(spacerWidth == 0);
    if (tabBarLeadSpacer_->width() != spacerWidth) {
        tabBarLeadSpacer_->setFixedWidth(spacerWidth);
        if (layout())
            layout()->activate();
    }
}

void TitleBar::setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts)
{
    shortcuts_ = shortcuts;
    if (addTabButton_)
        addTabButton_->setToolTip(QCoreApplication::translate("zetty", "新建本地终端 (%1)")
                                      .arg(shortcutTextFor(QStringLiteral("new-local"), shortcuts_)));
    if (settingsButton_)
        settingsButton_->setToolTip(QCoreApplication::translate("zetty", "设置 (%1)")
                                        .arg(shortcutTextFor(QStringLiteral("settings"), shortcuts_)));
}

void TitleBar::setMaximized(bool maximized)
{
#ifdef Q_OS_MACOS
    Q_UNUSED(maximized);
    // macOS uses the native titlebar traffic lights.
#else
    maximizeButton_->setIconType(maximized ? IconType::Restore : IconType::Maximize);
    maximizeButton_->setToolTip(maximized ? QCoreApplication::translate("zetty", "还原") : QCoreApplication::translate("zetty", "最大化"));
    maximizeButton_->setAccessibleName(maximized ? QCoreApplication::translate("zetty", "还原") : QCoreApplication::translate("zetty", "最大化"));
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
        windowDrag_.begin(window(), event);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TitleBar::mouseMoveEvent(QMouseEvent *event)
{
    if (!windowDrag_.isDragging() || !(event->buttons() & Qt::LeftButton)) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    if (windowDrag_.move(window(), event))
        event->accept();
}

void TitleBar::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        windowDrag_.end();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        windowDrag_.end();
        emit maximizeToggleRequested();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

} // namespace zetty
