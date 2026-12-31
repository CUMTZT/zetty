#include "ui/WorkspaceStatusBar.h"

#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QCoreApplication>

namespace zetty {

namespace {

QIcon makeStatusDot(const QColor &color)
{
    QPixmap pixmap(10, 10);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(QRectF(1.0, 1.0, 8.0, 8.0));
    return QIcon(pixmap);
}

} // namespace

WorkspaceStatusBar::WorkspaceStatusBar(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("workspaceStatusBar"));
    setFixedHeight(24);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAttribute(Qt::WA_StyledBackground, false);
    buildUi();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() {
                applyTheme();
                updateStateIcon();
                update();
            });
    applyTheme();
    setReady(0, 0);
}

void WorkspaceStatusBar::buildUi()
{
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(8, 0, 8, 0);
    layout->setSpacing(4);

    auto makeButton = [this](const QString &objectName, const QString &accessibleName) {
        auto *button = new QPushButton(this);
        button->setObjectName(objectName);
        button->setProperty("workspaceStatusSegment", true);
        button->setFlat(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setAutoDefault(false);
        button->setFixedHeight(22);
        button->setAccessibleName(accessibleName);
        return button;
    };
    auto makeLabel = [this](const QString &objectName, const QString &text,
                            const QString &accessibleName) {
        auto *label = new QLabel(text, this);
        label->setObjectName(objectName);
        label->setProperty("workspaceStatusLabel", true);
        label->setFocusPolicy(Qt::NoFocus);
        label->setAccessibleName(accessibleName);
        return label;
    };

    stateButton_ = makeButton(QStringLiteral("workspaceStatusState"),
                              QCoreApplication::translate("zetty", "会话状态"));
    stateButton_->setIconSize(QSize(10, 10));
    connect(stateButton_, &QPushButton::clicked, this, [this]() {
        if (canReconnect_)
            emit reconnectRequested();
    });
    layout->addWidget(stateButton_);

    sessionLabel_ = makeLabel(QStringLiteral("workspaceStatusSession"), QString(),
                              QCoreApplication::translate("zetty", "当前会话"));
    sessionLabel_->setTextInteractionFlags(Qt::NoTextInteraction);
    layout->addWidget(sessionLabel_);

    backendButton_ = makeButton(QStringLiteral("workspaceStatusBackend"),
                                QCoreApplication::translate("zetty", "SSH 后端"));
    backendButton_->setToolTip(QCoreApplication::translate("zetty", "编辑当前 SSH 主机"));
    connect(backendButton_, &QPushButton::clicked, this, [this]() {
        if (backendEditable_ && !profileId_.isEmpty())
            emit editProfileRequested(profileId_);
    });
    layout->addWidget(backendButton_);

    proxyButton_ = makeButton(QStringLiteral("workspaceStatusProxy"),
                              QCoreApplication::translate("zetty", "代理"));
    proxyButton_->setToolTip(QCoreApplication::translate("zetty", "打开临时代理重连"));
    connect(proxyButton_, &QPushButton::clicked, this,
            &WorkspaceStatusBar::proxyReconnectRequested);
    layout->addWidget(proxyButton_);

    layout->addStretch(1);

    tunnelButton_ = makeButton(QStringLiteral("workspaceStatusTunnels"),
                               QCoreApplication::translate("zetty", "SSH 隧道"));
    tunnelButton_->setToolTip(QCoreApplication::translate("zetty", "打开 SSH 隧道管理器"));
    connect(tunnelButton_, &QPushButton::clicked, this,
            &WorkspaceStatusBar::tunnelManagerRequested);
    layout->addWidget(tunnelButton_);

    vaultButton_ = makeButton(QStringLiteral("workspaceStatusVault"),
                              QCoreApplication::translate("zetty", "密码保险库"));
    vaultButton_->setIconSize(QSize(13, 13));
    connect(vaultButton_, &QPushButton::clicked, this,
            &WorkspaceStatusBar::vaultActionRequested);
    layout->addWidget(vaultButton_);

    encodingLabel_ = makeLabel(QStringLiteral("workspaceStatusEncoding"),
                               QStringLiteral("UTF-8"),
                               QCoreApplication::translate("zetty", "字符编码 UTF-8"));
    encodingLabel_->setToolTip(QCoreApplication::translate("zetty", "当前字符编码：UTF-8"));
    layout->addWidget(encodingLabel_);

    termLabel_ = makeLabel(QStringLiteral("workspaceStatusTerm"),
                           QStringLiteral("xterm-256color"),
                           QCoreApplication::translate("zetty", "终端类型 xterm-256color"));
    termLabel_->setToolTip(QCoreApplication::translate("zetty", "终端类型：xterm-256color"));
    layout->addWidget(termLabel_);

    gridLabel_ = makeLabel(QStringLiteral("workspaceStatusGrid"), QString(),
                           QCoreApplication::translate("zetty", "终端网格尺寸"));
    layout->addWidget(gridLabel_);

    zoomButton_ = makeButton(QStringLiteral("workspaceStatusZoom"),
                             QCoreApplication::translate("zetty", "终端缩放"));
    zoomButton_->setText(QStringLiteral("100%"));
    connect(zoomButton_, &QPushButton::clicked, this,
            &WorkspaceStatusBar::zoomResetRequested);
    layout->addWidget(zoomButton_);

    segmentBaseVisible_ = {
        {stateButton_, true},
        {sessionLabel_, false},
        {backendButton_, false},
        {proxyButton_, false},
        {tunnelButton_, false},
        {vaultButton_, false},
        {encodingLabel_, false},
        {termLabel_, false},
        {gridLabel_, false},
        {zoomButton_, false},
    };
    hideOrder_ = {
        termLabel_,
        encodingLabel_,
        backendButton_,
        gridLabel_,
        vaultButton_,
        tunnelButton_,
        sessionLabel_,
        proxyButton_,
        zoomButton_,
    };
}

void WorkspaceStatusBar::applyTheme()
{
    const Theme &t = theme();
    QString qss;
    qss += QStringLiteral(
               "QPushButton[workspaceStatusSegment=\"true\"] {\n"
               "  background: transparent; border: none; padding: 0px 4px;\n"
               "  min-height: 0px; color: %1; font-size: 11px; text-align: left;\n"
               "}\n"
               "QPushButton[workspaceStatusSegment=\"true\"]:hover {\n"
               "  background: %2; border-radius: 4px; color: %3;\n"
               "}\n"
               "QPushButton[workspaceStatusSegment=\"true\"]:pressed {\n"
               "  background: %4;\n"
               "}\n"
               "QLabel[workspaceStatusLabel=\"true\"] {\n"
               "  background: transparent; color: %1; font-size: 11px;\n"
               "  padding: 0px 4px;\n"
               "}\n")
               .arg(t.textSecondary.name(), t.hoverBg.name(),
                    t.textPrimary.name(), t.activeBg.name());
    qss += QStringLiteral("QLabel#workspaceStatusSession { color: %1; }\n")
               .arg(t.textPrimary.name());
    setStyleSheet(qss);
}

QString WorkspaceStatusBar::stateText() const
{
    return stateButton_ ? stateButton_->text() : QString();
}

void WorkspaceStatusBar::updateStateIcon()
{
    if (!stateButton_)
        return;
    const Theme &t = theme();
    QColor color = t.accent;
    if (stateKind_ == 1)
        color = t.success;
    else if (stateKind_ == 2)
        color = t.warning;
    else if (stateKind_ == 3)
        color = t.danger;
    stateButton_->setIcon(makeStatusDot(color));
}

void WorkspaceStatusBar::updateTunnelText(int activeTunnels)
{
    if (!tunnelButton_)
        return;
    const int count = qMax(0, activeTunnels);
    tunnelButton_->setText(QCoreApplication::translate("zetty", "隧道: %1").arg(count));
    tunnelButton_->setToolTip(QCoreApplication::translate("zetty", "打开 SSH 隧道管理器（活跃隧道 %1）")
                                  .arg(count));
    tunnelButton_->setAccessibleName(
        QCoreApplication::translate("zetty", "SSH 隧道：%1 条活跃").arg(count));
}

void WorkspaceStatusBar::updateResponsiveVisibility()
{
    if (updatingVisibility_ || segmentBaseVisible_.isEmpty())
        return;
    updatingVisibility_ = true;
    for (const auto &segment : segmentBaseVisible_)
        segment.first->setVisible(segment.second);

    const int available = qMax(0, width() - 16 - 4);
    const int spacing = layout() ? layout()->spacing() : 4;
    const auto requiredWidth = [&]() {
        int total = 0;
        int visibleCount = 0;
        for (const auto &segment : segmentBaseVisible_) {
            if (!segment.second || segment.first->isHidden())
                continue;
            total += segment.first->sizeHint().width();
            ++visibleCount;
        }
        if (visibleCount > 1)
            total += (visibleCount - 1) * spacing;
        return total;
    };
    for (QWidget *widget : hideOrder_) {
        if (requiredWidth() <= available)
            break;
        if (widget && !widget->isHidden())
            widget->hide();
    }
    updatingVisibility_ = false;
}

void WorkspaceStatusBar::updateVaultButton(bool visible, bool exists,
                                           bool unlocked)
{
    if (!vaultButton_)
        return;
    const Theme &t = theme();
    if (!visible || !exists) {
        vaultButton_->setText(QString());
        vaultButton_->setIcon(QIcon());
        return;
    }
    const IconType icon = unlocked ? IconType::Unlock : IconType::Lock;
    const QColor color = unlocked ? t.success : t.textSecondary;
    vaultButton_->setIcon(makeIcon(icon, color, 13));
    vaultButton_->setText(unlocked ? QCoreApplication::translate("zetty", "已解锁")
                                   : QCoreApplication::translate("zetty", "已锁定"));
    vaultButton_->setToolTip(unlocked
                                 ? QCoreApplication::translate("zetty", "密码保险库已解锁，点击立即锁定")
                                 : QCoreApplication::translate("zetty", "密码保险库已锁定，点击解锁"));
    vaultButton_->setAccessibleName(unlocked ? QCoreApplication::translate("zetty", "密码保险库已解锁")
                                             : QCoreApplication::translate("zetty", "密码保险库已锁定"));
    vaultButton_->setCursor(Qt::PointingHandCursor);
}

void WorkspaceStatusBar::setReady(int profileCount, int activeTunnels,
                                  bool vaultVisible, bool vaultExists,
                                  bool vaultUnlocked)
{
    if (!stateButton_)
        return;
    const QString text = QCoreApplication::translate("zetty", "就绪 · 共 %1 台主机").arg(qMax(0, profileCount));
    stateButton_->setText(text);
    stateButton_->setToolTip(text);
    stateButton_->setAccessibleName(QCoreApplication::translate("zetty", "工作区状态：%1").arg(text));
    stateButton_->setCursor(Qt::ArrowCursor);
    canReconnect_ = false;
    stateKind_ = 0;
    updateStateIcon();

    sessionLabel_->clear();
    backendButton_->setText(QString());
    proxyButton_->setText(QString());
    gridLabel_->clear();
    profileId_.clear();
    backendEditable_ = false;
    updateTunnelText(activeTunnels);
    updateVaultButton(vaultVisible, vaultExists, vaultUnlocked);
    zoomButton_->setText(QStringLiteral("100%"));
    zoomButton_->setToolTip(QCoreApplication::translate("zetty", "终端缩放：100%（点击重置）"));
    zoomButton_->setAccessibleName(QCoreApplication::translate("zetty", "终端缩放：100%，点击重置"));
    zoomButton_->setCursor(Qt::ArrowCursor);

    for (auto &segment : segmentBaseVisible_) {
        if (segment.first == stateButton_)
            segment.second = true;
        else if (segment.first == tunnelButton_)
            segment.second = activeTunnels > 0;
        else if (segment.first == vaultButton_)
            segment.second = vaultVisible && vaultExists;
        else
            segment.second = false;
    }
    updateResponsiveVisibility();
}

void WorkspaceStatusBar::setSession(const SessionInfo &info)
{
    if (!stateButton_)
        return;
    const QString state = info.stateText.isEmpty()
        ? QCoreApplication::translate("zetty", "已连接")
        : info.stateText;
    stateButton_->setText(state);
    stateButton_->setToolTip(info.canReconnect
                                 ? QCoreApplication::translate("zetty", "当前会话已断开，点击重新连接")
                                 : state);
    stateButton_->setAccessibleName(QCoreApplication::translate("zetty", "会话状态：%1").arg(state));
    stateButton_->setCursor(info.canReconnect ? Qt::PointingHandCursor
                                              : Qt::ArrowCursor);
    canReconnect_ = info.canReconnect;
    if (info.status == TabInfo::Status::Running)
        stateKind_ = 1;
    else if (info.status == TabInfo::Status::Starting
             || info.status == TabInfo::Status::Unknown) {
        stateKind_ = 2;
    } else {
        stateKind_ = 3;
    }
    updateStateIcon();

    sessionLabel_->setText(info.sessionText);
    sessionLabel_->setToolTip(info.sessionText);
    sessionLabel_->setAccessibleName(QCoreApplication::translate("zetty", "当前会话：%1").arg(info.sessionText));

    backendButton_->setText(info.backendText);
    backendButton_->setToolTip(info.backendText.isEmpty()
                                   ? QCoreApplication::translate("zetty", "编辑当前 SSH 主机")
                                   : QCoreApplication::translate("zetty", "点击编辑 SSH 主机：%1")
                                         .arg(info.backendText));
    backendButton_->setAccessibleName(
        QCoreApplication::translate("zetty", "SSH 后端：%1").arg(info.backendText));
    backendButton_->setCursor(info.backendEditable && !info.profileId.isEmpty()
                                  ? Qt::PointingHandCursor
                                  : Qt::ArrowCursor);
    profileId_ = info.profileId;
    backendEditable_ = info.backendEditable;

    proxyButton_->setText(info.proxyText);
    proxyButton_->setToolTip(info.proxyTooltip.isEmpty()
                                 ? QCoreApplication::translate("zetty", "打开临时代理重连")
                                 : info.proxyTooltip);
    proxyButton_->setAccessibleName(QCoreApplication::translate("zetty", "代理：%1").arg(info.proxyText));
    proxyButton_->setCursor(info.proxyText.isEmpty() ? Qt::ArrowCursor
                                                     : Qt::PointingHandCursor);

    const bool validGrid = info.columns > 0 && info.rows > 0;
    const QString gridText = validGrid
        ? QStringLiteral("%1 × %2").arg(info.columns).arg(info.rows)
        : QString();
    gridLabel_->setText(gridText);
    gridLabel_->setToolTip(gridText.isEmpty()
                               ? QCoreApplication::translate("zetty", "终端网格尺寸尚未就绪")
                               : QCoreApplication::translate("zetty", "终端网格尺寸：%1").arg(gridText));
    gridLabel_->setAccessibleName(gridText.isEmpty()
                                      ? QCoreApplication::translate("zetty", "终端网格尺寸尚未就绪")
                                      : QCoreApplication::translate("zetty", "终端网格：%1").arg(gridText));
    const int zoom = qMax(1, info.zoomPercent);
    zoomButton_->setText(QStringLiteral("%1%").arg(zoom));
    zoomButton_->setToolTip(QCoreApplication::translate("zetty", "终端缩放：%1%（点击重置为 100%）").arg(zoom));
    zoomButton_->setAccessibleName(
        QCoreApplication::translate("zetty", "终端缩放：%1%，点击重置").arg(zoom));
    zoomButton_->setCursor(Qt::PointingHandCursor);
    updateTunnelText(info.activeTunnels);
    updateVaultButton(info.vaultVisible, info.vaultExists, info.vaultUnlocked);

    for (auto &segment : segmentBaseVisible_) {
        if (segment.first == stateButton_)
            segment.second = true;
        else if (segment.first == sessionLabel_)
            segment.second = !info.sessionText.isEmpty();
        else if (segment.first == backendButton_)
            segment.second = !info.backendText.isEmpty();
        else if (segment.first == proxyButton_)
            segment.second = !info.proxyText.isEmpty();
        else if (segment.first == vaultButton_)
            segment.second = info.vaultVisible && info.vaultExists;
        else if (segment.first == gridLabel_)
            segment.second = validGrid;
        else if (segment.first == zoomButton_)
            segment.second = true;
        else
            segment.second = true;
    }
    updateResponsiveVisibility();
}

void WorkspaceStatusBar::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.fillRect(rect(), t.headerBg);
    painter.setPen(t.border);
    painter.drawLine(0, 0, width() - 1, 0);
}

void WorkspaceStatusBar::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateResponsiveVisibility();
}

void WorkspaceStatusBar::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateResponsiveVisibility();
}

} // namespace zetty
