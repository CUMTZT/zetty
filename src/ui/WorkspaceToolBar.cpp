#include "ui/WorkspaceToolBar.h"

#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QLayout>
#include <QPainter>
#include <QResizeEvent>
#include <QShowEvent>
#include <QStyle>
#include <QToolButton>

namespace zerminal {

namespace {
constexpr int kToolBarHeight = 32;
constexpr int kWideTextThreshold = 1050;
} // namespace

WorkspaceToolBar::WorkspaceToolBar(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("workspaceToolBar"));
    setFixedHeight(kToolBarHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_StyledBackground, false);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(8, 0, 8, 0);
    layout->setSpacing(3);

    quickConnect_ = makeButton(
        IconType::Connections, QStringLiteral("workspaceToolQuickConnect"),
        QStringLiteral("快速连接"), QStringLiteral("快速连接"),
        QStringLiteral("快速连接 SSH 主机"));
    connect(quickConnect_, &QToolButton::clicked, this,
            &WorkspaceToolBar::quickConnectRequested);
    layout->addWidget(quickConnect_);

    newHost_ = makeButton(
        IconType::Plus, QStringLiteral("workspaceToolNewHost"),
        QStringLiteral("新建主机"), QStringLiteral("新建主机"),
        QStringLiteral("新建 SSH 主机配置"));
    connect(newHost_, &QToolButton::clicked, this, &WorkspaceToolBar::newHostRequested);
    layout->addWidget(newHost_);

    localTerminal_ = makeButton(
        IconType::Terminal, QStringLiteral("workspaceToolLocalTerminal"),
        QStringLiteral("本地终端"), QStringLiteral("本地终端"),
        QStringLiteral("新建本地终端"), QStringLiteral("new-local"));
    connect(localTerminal_, &QToolButton::clicked, this,
            &WorkspaceToolBar::newLocalTerminalRequested);
    layout->addWidget(localTerminal_);

    addSeparator();

    reconnect_ = makeButton(
        IconType::Reconnect, QStringLiteral("workspaceToolReconnect"),
        QStringLiteral("重新连接"), QStringLiteral("重新连接"),
        QStringLiteral("重新连接当前会话"));
    connect(reconnect_, &QToolButton::clicked, this, &WorkspaceToolBar::reconnectRequested);
    layout->addWidget(reconnect_);

    duplicateTab_ = makeButton(
        IconType::Copy, QStringLiteral("workspaceToolDuplicateTab"),
        QStringLiteral("复制标签页"), QStringLiteral("复制标签页"),
        QStringLiteral("复制当前标签页"));
    connect(duplicateTab_, &QToolButton::clicked, this,
            &WorkspaceToolBar::duplicateTabRequested);
    layout->addWidget(duplicateTab_);

    sftp_ = makeButton(
        IconType::FolderOpen, QStringLiteral("workspaceToolSftp"),
        QStringLiteral("SFTP"), QStringLiteral("SFTP"),
        QStringLiteral("在当前 SSH 会话中打开 SFTP"));
    connect(sftp_, &QToolButton::clicked, this, &WorkspaceToolBar::sftpRequested);
    layout->addWidget(sftp_);

    find_ = makeButton(
        IconType::Search, QStringLiteral("workspaceToolFind"),
        QStringLiteral("查找"), QStringLiteral("查找"),
        QStringLiteral("在当前终端中查找"), QStringLiteral("find"));
    connect(find_, &QToolButton::clicked, this, &WorkspaceToolBar::findRequested);
    layout->addWidget(find_);

    addSeparator();

    tunnels_ = makeButton(
        IconType::Shield, QStringLiteral("workspaceToolTunnels"),
        QStringLiteral("SSH 隧道"), QStringLiteral("SSH 隧道"),
        QStringLiteral("打开 SSH 隧道管理器"));
    connect(tunnels_, &QToolButton::clicked, this,
            &WorkspaceToolBar::tunnelManagerRequested);
    layout->addWidget(tunnels_);

    splitRight_ = makeButton(
        IconType::SplitRight, QStringLiteral("workspaceToolSplitRight"),
        QStringLiteral("向右分屏"), QStringLiteral("向右分屏"),
        QStringLiteral("向右分割当前窗格"), QStringLiteral("split-right"));
    connect(splitRight_, &QToolButton::clicked, this,
            [this]() { emit splitRequested(Qt::Horizontal); });
    layout->addWidget(splitRight_);

    splitDown_ = makeButton(
        IconType::SplitDown, QStringLiteral("workspaceToolSplitDown"),
        QStringLiteral("向下分屏"), QStringLiteral("向下分屏"),
        QStringLiteral("向下分割当前窗格"), QStringLiteral("split-down"));
    connect(splitDown_, &QToolButton::clicked, this,
            [this]() { emit splitRequested(Qt::Vertical); });
    layout->addWidget(splitDown_);

    zoomOut_ = makeButton(
        IconType::ZoomOut, QStringLiteral("workspaceToolZoomOut"),
        QStringLiteral("缩小"), QStringLiteral("缩小终端字号"),
        QStringLiteral("缩小当前窗口终端字号"), QStringLiteral("zoom-out"));
    connect(zoomOut_, &QToolButton::clicked, this, &WorkspaceToolBar::zoomOutRequested);
    layout->addWidget(zoomOut_);

    zoomIn_ = makeButton(
        IconType::ZoomIn, QStringLiteral("workspaceToolZoomIn"),
        QStringLiteral("放大"), QStringLiteral("放大终端字号"),
        QStringLiteral("放大当前窗口终端字号"), QStringLiteral("zoom-in"));
    connect(zoomIn_, &QToolButton::clicked, this, &WorkspaceToolBar::zoomInRequested);
    layout->addWidget(zoomIn_);

    layout->addStretch(1);

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() {
                applyTheme();
                update();
            });
    applyTheme();
    updateTooltips();
    setState(State());
}

QToolButton *WorkspaceToolBar::makeButton(IconType icon, const QString &objectName,
                                          const QString &text,
                                          const QString &accessibleName,
                                          const QString &tooltipBase,
                                          const QString &shortcutId)
{
    auto *button = new QToolButton(this);
    button->setObjectName(objectName);
    button->setText(text);
    button->setAccessibleName(accessibleName);
    button->setToolTip(tooltipBase);
    button->setProperty("workspaceToolButton", true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setAutoRaise(true);
    button->setCursor(Qt::PointingHandCursor);
    button->setIconSize(QSize(16, 16));
    button->setFixedHeight(26);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    buttons_.append(button);
    icons_.insert(button, icon);
    baseTooltips_.insert(button, tooltipBase);
    if (!shortcutId.isEmpty())
        shortcutIds_.insert(button, shortcutId);
    return button;
}

void WorkspaceToolBar::addSeparator()
{
    auto *separator = new QFrame(this);
    separator->setObjectName(QStringLiteral("workspaceToolSeparator"));
    separator->setProperty("workspaceToolSeparator", true);
    separator->setFrameShape(QFrame::NoFrame);
    separator->setAttribute(Qt::WA_StyledBackground, true);
    separator->setFocusPolicy(Qt::NoFocus);
    separator->setFixedSize(1, 18);
    if (auto *layout = qobject_cast<QHBoxLayout *>(this->layout())) {
        layout->addSpacing(3);
        layout->addWidget(separator);
        layout->addSpacing(3);
    }
}

void WorkspaceToolBar::setState(const State &state)
{
    state_ = state;
    reconnect_->setEnabled(state.canReconnect);
    duplicateTab_->setEnabled(state.canDuplicate);
    sftp_->setEnabled(state.activePaneRemote);
    find_->setEnabled(state.canSearch);
    splitRight_->setEnabled(state.hasActivePane);
    splitDown_->setEnabled(state.hasActivePane);
    zoomOut_->setEnabled(state.hasActivePane);
    zoomIn_->setEnabled(state.hasActivePane);
    applySftpVisual();
    updateTooltips();
}

void WorkspaceToolBar::applySftpVisual()
{
    if (!sftp_)
        return;
    const bool open = state_.sftpOpen;
    if (sftp_->property("panelOpen").toBool() == open)
        return;
    sftp_->setProperty("panelOpen", open);
    sftp_->style()->unpolish(sftp_);
    sftp_->style()->polish(sftp_);
    sftp_->update();
    updateIcons();
}

void WorkspaceToolBar::setShortcutConfig(
    const QMap<QString, ShortcutState> &shortcuts)
{
    shortcuts_ = shortcuts;
    updateTooltips();
}

void WorkspaceToolBar::updateTooltips()
{
    for (QToolButton *button : buttons_) {
        QString tip = baseTooltips_.value(button);
        const QString shortcutId = shortcutIds_.value(button);
        if (!shortcutId.isEmpty()) {
            const QString shortcut = shortcutTextFor(shortcutId, shortcuts_);
            if (!shortcut.isEmpty())
                tip += QStringLiteral(" (%1)").arg(shortcut);
        }
        if (button == sftp_ && state_.sftpOpen)
            tip += QStringLiteral(" · 已打开");
        button->setToolTip(tip);
    }
}

void WorkspaceToolBar::applyTheme()
{
    const Theme &t = theme();
    QString qss = QStringLiteral(
        "QToolButton[workspaceToolButton=\"true\"] {\n"
        "  background: transparent; border: none; border-radius: 4px;\n"
        "  padding: 0px 7px; color: %1; font-size: 12px;\n"
        "  min-height: 0px;\n"
        "}\n"
        "QToolButton[workspaceToolButton=\"true\"]:hover {\n"
        "  background: %2; color: %3;\n"
        "}\n"
        "QToolButton[workspaceToolButton=\"true\"]:pressed {\n"
        "  background: %4; color: %3;\n"
        "}\n"
        "QToolButton[workspaceToolButton=\"true\"]:disabled {\n"
        "  color: %5;\n"
        "}\n"
        "QToolButton[workspaceToolButton=\"true\"][panelOpen=\"true\"] {\n"
        "  background: %4; color: %6;\n"
        "}\n"
        "QFrame[workspaceToolSeparator=\"true\"] {\n"
        "  background: %7; border: none;\n"
        "}\n")
        .arg(t.textSecondary.name(), t.hoverBg.name(), t.textPrimary.name(),
             t.activeBg.name(), t.textMuted.name(), t.accent.name(),
             t.border.name());
    setStyleSheet(qss);
    updateIcons();
}

void WorkspaceToolBar::updateIcons()
{
    const Theme &t = theme();
    for (QToolButton *button : buttons_) {
        const IconType iconType = icons_.value(button);
        const bool active = (button == sftp_ && state_.sftpOpen);
        const QColor color = active ? t.accent : t.textSecondary;
        QIcon icon = makeIcon(iconType, color, 16);
        icon.addPixmap(makeIcon(iconType, t.textMuted, 16).pixmap(16, 16),
                       QIcon::Disabled);
        button->setIcon(icon);
    }
}

void WorkspaceToolBar::updateResponsiveMode()
{
    const bool compact = width() < kWideTextThreshold;
    const Qt::ToolButtonStyle style =
        compact ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon;
    compact_ = compact;
    bool changed = false;
    for (QToolButton *button : buttons_) {
        if (button->toolButtonStyle() != style) {
            button->setToolButtonStyle(style);
            button->updateGeometry();
            changed = true;
        }
    }
    if (changed) {
        if (QLayout *layout = this->layout())
            layout->activate();
    }
}

void WorkspaceToolBar::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.fillRect(rect(), t.headerBg);
    painter.setPen(t.border);
    painter.drawLine(0, height() - 1, width() - 1, height() - 1);
}

void WorkspaceToolBar::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateResponsiveMode();
}

void WorkspaceToolBar::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateResponsiveMode();
}

} // namespace zerminal
