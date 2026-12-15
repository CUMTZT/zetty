#include "ui/Pane.h"
#include "core/QtCompat.h"

#include "ui/IconButton.h"
#include "ui/ShortcutUtils.h"
#include "ui/SftpPanel.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QDir>
#include <QEvent>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEnterEvent>
#endif
#include <QFileInfo>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSplitter>
#include <QSysInfo>
#include <QTimer>
#include <QVBoxLayout>

namespace zerminal {

namespace {

QColor withAlpha(const QColor &c, int alpha)
{
    return QColor(c.red(), c.green(), c.blue(), alpha);
}

QColor blend(const QColor &a, const QColor &b, qreal amount)
{
    QColor result;
    result.setRedF(a.redF() * (1.0 - amount) + b.redF() * amount);
    result.setGreenF(a.greenF() * (1.0 - amount) + b.greenF() * amount);
    result.setBlueF(a.blueF() * (1.0 - amount) + b.blueF() * amount);
    return result;
}

QString localConnectionLabel()
{
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty())
        user = qEnvironmentVariable("USERNAME");
    if (user.isEmpty())
        user = QFileInfo(QDir::homePath()).fileName();
    const QString host = QSysInfo::machineHostName();
    if (user.isEmpty() || host.isEmpty())
        return QString();
    return user + QLatin1Char('@') + host;
}

} // namespace

class PaneDragHandle : public QWidget {
    Q_OBJECT

public:
    explicit PaneDragHandle(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setFixedSize(14, 24);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::OpenHandCursor);
        setToolTip(QStringLiteral("拖动以调整分屏（拖到其他窗格的上/下/左/右边缘）"));
        setAccessibleName(QStringLiteral("拖动以调整分屏"));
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
            setCursor(Qt::ClosedHandCursor);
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
            setCursor(Qt::OpenHandCursor);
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

/// Compact pane header with connection status/label and reconnect/SFTP/split/close
/// controls. The connection label is painted, while the controls are real buttons.
class PaneHeader : public QWidget {
    Q_OBJECT

public:
    explicit PaneHeader(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setFixedHeight(32);
        setAttribute(Qt::WA_Hover, false);
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(0, 3, 7, 3);
        layout->setSpacing(2);
        layout->addStretch(1);
        dragHandle_ = new PaneDragHandle(this);
        dragHandle_->hide();
        layout->insertWidget(0, dragHandle_);
        reconnect_ = new QPushButton(this);
        reconnect_->setObjectName(QStringLiteral("paneReconnectButton"));
        reconnect_->setFlat(true);
        reconnect_->setText(QStringLiteral("重新连接"));
        reconnect_->setIcon(makeIcon(IconType::Reconnect, theme().textSecondary, 16));
        reconnect_->setIconSize(QSize(16, 16));
        reconnect_->setFixedHeight(24);
        reconnect_->setCursor(Qt::PointingHandCursor);
        reconnect_->setFocusPolicy(Qt::NoFocus);
        reconnect_->setToolTip(QStringLiteral("重新连接当前会话"));
        reconnect_->setAccessibleName(QStringLiteral("重新连接"));
        layout->addWidget(reconnect_);
        sftp_ = new QPushButton(this);
        sftp_->setObjectName(QStringLiteral("paneSftpButton"));
        sftp_->setFlat(true);
        sftp_->setText(QStringLiteral("SFTP"));
        sftp_->setIcon(makeIcon(IconType::FolderOpen, theme().textSecondary, 16));
        sftp_->setIconSize(QSize(16, 16));
        sftp_->setFixedHeight(24);
        sftp_->setCursor(Qt::PointingHandCursor);
        sftp_->setFocusPolicy(Qt::NoFocus);
        sftp_->setToolTip(QStringLiteral("SFTP 文件传输"));
        sftp_->setAccessibleName(QStringLiteral("SFTP 文件传输"));
        sftp_->hide();
        layout->addWidget(sftp_);
        splitRight_ = new IconButton(IconType::SplitRight, IconButton::Variant::Normal,
                                     QSize(24, 24), this);
        splitRight_->setToolTip(QStringLiteral("向右分割 (%1)")
                                    .arg(shortcutText(QStringLiteral("Ctrl+Shift+E"))));
        splitRight_->setAccessibleName(QStringLiteral("向右分割"));
        layout->addWidget(splitRight_);
        splitDown_ = new IconButton(IconType::SplitDown, IconButton::Variant::Normal,
                                    QSize(24, 24), this);
        splitDown_->setToolTip(QStringLiteral("向下分割 (%1)")
                                   .arg(shortcutText(QStringLiteral("Ctrl+Shift+O"))));
        splitDown_->setAccessibleName(QStringLiteral("向下分割"));
        layout->addWidget(splitDown_);
        close_ = new IconButton(IconType::Close, IconButton::Variant::Normal,
                                QSize(24, 24), this);
        close_->setToolTip(QStringLiteral("关闭窗格 (%1)")
                               .arg(shortcutText(QStringLiteral("Ctrl+Shift+W"))));
        close_->setAccessibleName(QStringLiteral("关闭窗格"));
        layout->addWidget(close_);

        connect(dragHandle_, &PaneDragHandle::pressed, this,
                [this]() { emit activated(); });
        connect(dragHandle_, &PaneDragHandle::dragStarted, this,
                [this](const QPoint &globalPos) { emit dragStarted(globalPos); });
        connect(dragHandle_, &PaneDragHandle::dragMoved, this,
                [this](const QPoint &globalPos) { emit dragMoved(globalPos); });
        connect(dragHandle_, &PaneDragHandle::dragFinished, this,
                [this](const QPoint &globalPos) { emit dragFinished(globalPos); });
        connect(reconnect_, &QPushButton::clicked, this,
                [this]() { emit reconnectRequested(); });
        connect(sftp_, &QPushButton::clicked, this,
                [this]() { emit sftpRequested(); });
        connect(splitRight_, &QAbstractButton::clicked, this,
                [this]() { emit splitRightRequested(); });
        connect(splitDown_, &QAbstractButton::clicked, this,
                [this]() { emit splitDownRequested(); });
        connect(close_, &QAbstractButton::clicked, this, [this]() { emit closeRequested(); });
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
                [this]() {
                    reconnect_->setIcon(makeIcon(IconType::Reconnect,
                                                 theme().textSecondary, 16));
                    sftp_->setIcon(makeIcon(IconType::FolderOpen, theme().textSecondary, 16));
                    dragHandle_->update();
                    update();
                });
    }

    void setBadge(const QString &badge)
    {
        badge_ = badge;
        update();
    }

    void setStatus(TabInfo::Status status)
    {
        status_ = status;
        update();
    }

    void setActive(bool active)
    {
        active_ = active;
        update();
    }

    void setConnectionLabel(const QString &label)
    {
        label_ = label;
        update();
    }

    void setSftpAvailable(bool available)
    {
        sftp_->setVisible(available);
        update();
    }

    void setDragHandleVisible(bool visible)
    {
        dragHandle_->setVisible(visible);
        dragHandle_->update();
        update();
    }

signals:
    void activated();
    void dragStarted(const QPoint &globalPos);
    void dragMoved(const QPoint &globalPos);
    void dragFinished(const QPoint &globalPos);
    void reconnectRequested();
    void sftpRequested();
    void splitRightRequested();
    void splitDownRequested();
    void closeRequested();

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            emit activated();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        const Theme &t = theme();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        QPainterPath shape;
        const qreal radius = 0.0;
        shape.moveTo(0, height());
        shape.lineTo(0, radius);
        shape.quadTo(0, 0, radius, 0);
        shape.lineTo(width() - radius, 0);
        shape.quadTo(width(), 0, width(), radius);
        shape.lineTo(width(), height());
        shape.closeSubpath();
        const QColor bg = t.headerBg;
        painter.fillPath(shape, bg);

        const qreal contentLeft = dragHandle_ && dragHandle_->isVisible()
            ? dragHandle_->geometry().right() + 4.0 : 0.0;
        QColor dotColor = t.textMuted;
        if (status_ == TabInfo::Running)
            dotColor = t.success;
        else if (status_ == TabInfo::Starting)
            dotColor = t.warning;
        else if (status_ == TabInfo::Exited)
            dotColor = t.danger;
        painter.setPen(Qt::NoPen);
        painter.setBrush(dotColor);
        painter.drawEllipse(QPointF(contentLeft + 14.0, height() / 2.0), 3.4, 3.4);

        const qreal buttonLeft = reconnect_ && reconnect_->x() > 50
            ? reconnect_->x() - 7.0
            : (sftp_ && sftp_->isVisible() && sftp_->x() > 50
                   ? sftp_->x() - 7.0
                   : (splitRight_ && splitRight_->x() > 50 ? splitRight_->x() - 7.0
                                                           : width() - 86.0));
        qreal rightLimit = buttonLeft;

        if (!badge_.isEmpty()) {
            const QFont badgeFont = uiFont(10, QFont::DemiBold);
            const QFontMetricsF bm(badgeFont);
            const qreal badgeWidth = bm.horizontalAdvance(badge_) + 14.0;
            const qreal labelStart = contentLeft + 25.0;
            const qreal badgeLeft = rightLimit - badgeWidth;
            if (badgeLeft > labelStart + 63.0) {
                const QRectF badgeRect(badgeLeft, 8.0, badgeWidth, 18.0);
                painter.setPen(Qt::NoPen);
                painter.setBrush(withAlpha(t.accent, 36));
                painter.drawRoundedRect(badgeRect, 9.0, 9.0);
                painter.setFont(badgeFont);
                painter.setPen(t.accent);
                painter.drawText(badgeRect, Qt::AlignCenter, badge_);
                rightLimit = badgeLeft - 7.0;
            }
        }

        const QFont labelFont = uiFont(12, QFont::Medium);
        const QFontMetricsF labelMetrics(labelFont);
        const qreal labelLeft = contentLeft + 25.0;
        const qreal labelWidth = qMax<qreal>(10.0, rightLimit - labelLeft);
        painter.setFont(labelFont);
        painter.setPen(active_ ? t.textPrimary : t.textSecondary);
        painter.drawText(QRectF(labelLeft, 0, labelWidth, height()),
                         Qt::AlignVCenter | Qt::AlignLeft,
                         labelMetrics.elidedText(label_, Qt::ElideRight, labelWidth));
    }

private:
    PaneDragHandle *dragHandle_ = nullptr;
    QPushButton *reconnect_ = nullptr;
    QPushButton *sftp_ = nullptr;
    IconButton *splitRight_ = nullptr;
    IconButton *splitDown_ = nullptr;
    IconButton *close_ = nullptr;
    QString badge_;
    QString label_;
    TabInfo::Status status_ = TabInfo::Running;
    bool active_ = false;
};

/// Floating reconnect banner shown over the terminal when a session exits.
class PaneBanner : public QWidget {
public:
    explicit PaneBanner(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setFixedHeight(40);
        setAttribute(Qt::WA_StyledBackground, false);
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(14, 6, 10, 6);
        layout->setSpacing(6);
        layout->addStretch(1);
        reconnect_ = new QPushButton(QStringLiteral("重新连接"), this);
        reconnect_->setProperty("role", "primarySmall");
        reconnect_->setFixedHeight(26);
        reconnect_->setFocusPolicy(Qt::NoFocus);
        reconnect_->setCursor(Qt::PointingHandCursor);
        layout->addWidget(reconnect_);
        close_ = new QPushButton(QStringLiteral("关闭"), this);
        close_->setProperty("role", "small");
        close_->setFixedHeight(26);
        close_->setFocusPolicy(Qt::NoFocus);
        close_->setCursor(Qt::PointingHandCursor);
        layout->addWidget(close_);
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
                [this]() { update(); });
    }

    QPushButton *reconnectButton() const { return reconnect_; }
    QPushButton *closeButton() const { return close_; }

    void setMessage(const QString &message)
    {
        message_ = message;
        setToolTip(message);
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const Theme &t = theme();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath path;
        path.addRoundedRect(r, 10.0, 10.0);
        painter.fillPath(path, t.panelBg);
        painter.setPen(QPen(t.borderStrong, 1.0));
        painter.drawPath(path);

        const qreal right = reconnect_ && reconnect_->x() > 20
            ? reconnect_->x() - 10.0
            : width() - 10.0;
        const qreal width = qMax<qreal>(0.0, right - 14.0);
        if (width <= 0.0)
            return;
        const QFont font = uiFont(12, QFont::Medium);
        painter.setFont(font);
        painter.setPen(t.textPrimary);
        const QFontMetricsF metrics(font);
        painter.drawText(QRectF(14.0, 0, width, height()), Qt::AlignVCenter | Qt::AlignLeft,
                         metrics.elidedText(message_, Qt::ElideRight, width));
    }

private:
    QPushButton *reconnect_ = nullptr;
    QPushButton *close_ = nullptr;
    QString message_;
};

Pane::Pane(const SessionRequest &request, QWidget *parent)
    : QWidget(parent)
    , request_(request)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumSize(240, 150);
    setAttribute(Qt::WA_StyledBackground, false);
    local_ = request.isLocal;
    displayName_ = local_ ? QStringLiteral("本地终端") : QStringLiteral("SSH 会话");

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);
    header_ = new PaneHeader(this);
    contentSplitter_ = new QSplitter(Qt::Horizontal, this);
    contentSplitter_->setObjectName(QStringLiteral("paneContentSplitter"));
    contentSplitter_->setChildrenCollapsible(false);
    contentSplitter_->setHandleWidth(4);
    contentSplitter_->setOpaqueResize(true);
    view_ = new TerminalView(contentSplitter_);
    contentSplitter_->addWidget(view_);
    connect(contentSplitter_, &QSplitter::splitterMoved, this,
            [this]() { layoutBanner(); });
    layout->addWidget(header_);
    layout->addWidget(contentSplitter_, 1);

    banner_ = new PaneBanner(this);
    banner_->hide();

    connect(header_, &PaneHeader::activated, this, &Pane::activatePane);
    connect(header_, &PaneHeader::reconnectRequested, this,
            [this]() { emit reconnectRequested(this); });
    connect(header_, &PaneHeader::dragStarted, this,
            [this](const QPoint &globalPos) { emit paneDragStarted(this, globalPos); });
    connect(header_, &PaneHeader::dragMoved, this,
            [this](const QPoint &globalPos) { emit paneDragMoved(this, globalPos); });
    connect(header_, &PaneHeader::dragFinished, this,
            [this](const QPoint &globalPos) { emit paneDragFinished(this, globalPos); });
    connect(header_, &PaneHeader::sftpRequested, this,
            [this]() { emit sftpRequested(this); });
    connect(header_, &PaneHeader::splitRightRequested, this, [this]() {
        emit splitRequested(this, Qt::Horizontal, request_);
    });
    connect(header_, &PaneHeader::splitDownRequested, this, [this]() {
        emit splitRequested(this, Qt::Vertical, request_);
    });
    connect(header_, &PaneHeader::closeRequested, this,
            [this]() { emit closeRequested(this); });
    connect(view_, &TerminalView::stateChanged, this, &Pane::onViewStateChanged);
    connect(view_, &TerminalView::titleChanged, this, &Pane::onViewTitleChanged);
    connect(view_, &TerminalView::splitRequested, this,
            [this](Qt::Orientation orientation) {
                emit splitRequested(this, orientation, request_);
            });
    connect(view_, &TerminalView::closePaneRequested, this,
            [this]() { emit closeRequested(this); });
    connect(view_, &TerminalView::reconnectRequested, this,
            [this]() { emit reconnectRequested(this); });
    connect(view_, &TerminalView::focusGainedTerminal, this,
            [this]() { emit activated(this); });
    connect(banner_->reconnectButton(), &QPushButton::clicked, this,
            [this]() { emit reconnectRequested(this); });
    connect(banner_->closeButton(), &QPushButton::clicked, this,
            [this]() { emit closeRequested(this); });
    connect(qApp, &QApplication::focusChanged, this,
            [this](QWidget *, QWidget *now) {
                if (!sftpPanel_ || !now)
                    return;
                if (now == sftpPanel_ || sftpPanel_->isAncestorOf(now))
                    activatePane();
            });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });

    updateHeaderState();
}

Pane::~Pane()
{
    // The focus tracker above is application-wide; make sure it cannot fire
    // while children are being torn down.
    QObject::disconnect(qApp, nullptr, this, nullptr);
}

void Pane::setPromptHandler(TerminalView::PromptHandler handler)
{
    promptHandler_ = handler;
    view_->setPromptHandler(std::move(handler));
}

void Pane::openSftpPanel(const SftpLaunchSpec &spec)
{
    if (local_)
        return;
    if (sftpPanel_) {
        sftpPanel_->show();
        return;
    }

    sftpPanel_ = new SftpPanel(spec, promptHandler_, contentSplitter_);
    connect(sftpPanel_, &SftpPanel::closed, this, [this]() { closeSftpPanel(); });
    sftpPanel_->setMinimumWidth(380);
    contentSplitter_->addWidget(sftpPanel_);
    contentSplitter_->setStretchFactor(0, 1);
    contentSplitter_->setStretchFactor(1, 0);
    view_->setMinimumWidth(220);
    sftpPanel_->show();
    const int total = contentSplitter_->width() > 0 ? contentSplitter_->width() : width();
    const int sidebar = qBound(380, qRound(total * 0.38), 560);
    contentSplitter_->setSizes({qMax(1, total - sidebar), sidebar});
    layoutBanner();
    QTimer::singleShot(0, this, [this]() { layoutBanner(); });
}

void Pane::closeSftpPanel()
{
    if (!sftpPanel_)
        return;
    SftpPanel *panel = sftpPanel_;
    sftpPanel_ = nullptr;
    panel->hide();
    panel->setParent(nullptr);
    panel->deleteLater();
    layoutBanner();
    QTimer::singleShot(0, this, [this]() { layoutBanner(); });
    if (view_ && isVisible())
        view_->focusTerminal();
}

void Pane::updateMetadata(const LaunchSpec &spec)
{
    displayName_ = spec.displayName.trimmed();
    if (displayName_.isEmpty())
        displayName_ = spec.isLocal ? QStringLiteral("本地终端") : QStringLiteral("SSH 会话");
    detail_ = spec.detail;
    if (spec.isLocal) {
        connectionLabel_ = localConnectionLabel();
        if (connectionLabel_.isEmpty())
            connectionLabel_ = displayName_;
    } else {
        connectionLabel_ = spec.detail;
        const int jumpSeparator = connectionLabel_.indexOf(QStringLiteral("  ·  "));
        if (jumpSeparator >= 0)
            connectionLabel_.truncate(jumpSeparator);
        if (connectionLabel_.isEmpty()
            || connectionLabel_.startsWith(QStringLiteral("会话恢复失败"))) {
            connectionLabel_ = displayName_;
        }
    }
    jumpNames_ = spec.jumpHostNames;
    builtinSsh_ = (spec.backend == LaunchBackend::BuiltinSsh);
    local_ = spec.isLocal;
    request_ = spec.request;
    header_->setSftpAvailable(!local_);
}

QString Pane::connectionBadge() const
{
    if (local_)
        return QString();
    const QString jump = jumpNames_.isEmpty()
        ? QString()
        : QStringLiteral("跳板 ×%1").arg(jumpNames_.size());
    if (builtinSsh_) {
        if (!jump.isEmpty())
            return QStringLiteral("内置 · %1").arg(jump);
        return QStringLiteral("内置 SSH");
    }
    return jump;
}

void Pane::updateHeaderState()
{
    header_->setStatus(tabStatus());
    header_->setActive(active_);
    header_->setBadge(connectionBadge());
    header_->setConnectionLabel(connectionLabel_);
    QString tip = displayName_;
    if (!detail_.isEmpty())
        tip += QLatin1Char('\n') + detail_;
    const QString terminalTitle = view_->terminalTitle().trimmed();
    if (!terminalTitle.isEmpty() && terminalTitle != displayName_)
        tip += QStringLiteral("\n终端标题：") + terminalTitle;
    header_->setToolTip(tip);
}

void Pane::updateConnectionBanner()
{
    const TerminalView::State state = view_->state();
    if (state == TerminalView::State::Exited) {
        const QString message = view_->lastExitMessage();
        banner_->setMessage(message.isEmpty() ? QStringLiteral("会话已结束")
                                              : QStringLiteral("会话已结束 · ") + message);
        banner_->show();
        layoutBanner();
        banner_->raise();
    } else if (state == TerminalView::State::Disconnected) {
        const QString message = view_->lastExitMessage();
        banner_->setMessage(message.isEmpty() ? QStringLiteral("会话未自动重连")
                                              : message);
        banner_->show();
        layoutBanner();
        banner_->raise();
    } else {
        banner_->hide();
    }
}

void Pane::layoutBanner()
{
    if (!banner_ || !view_)
        return;
    const QRect viewRect(view_->mapTo(this, QPoint(0, 0)), view_->size());
    const int width = qMax(160, qMin(620, viewRect.width() - 32));
    const int height = banner_->height() > 0 ? banner_->height() : 40;
    const int x = viewRect.x() + (viewRect.width() - width) / 2;
    const int y = viewRect.y() + qMax(8, viewRect.height() - height - 12);
    banner_->setGeometry(x, y, width, height);
}

bool Pane::startSession(const LaunchSpec &spec)
{
    updateMetadata(spec);
    const bool started = view_->startSession(spec);
    updateHeaderState();
    updateConnectionBanner();
    // The view emits stateChanged while starting; emit titleChanged so the tab
    // picks up the new profile name even if the terminal title stayed empty.
    emit titleChanged(this);
    return started;
}

void Pane::showDisconnected(const LaunchSpec &spec, const QString &reason)
{
    updateMetadata(spec);
    view_->showDisconnected(spec, reason);
    updateHeaderState();
    updateConnectionBanner();
}

void Pane::applySettings(const AppearanceSettings &appearance, const TerminalSettings &terminal)
{
    view_->applyAppearance(appearance);
    view_->applyTerminalSettings(terminal);
}

void Pane::setActive(bool active)
{
    if (active_ == active)
        return;
    active_ = active;
    header_->setActive(active);
    update();
}

void Pane::setFramed(bool framed)
{
    if (framed_ == framed)
        return;
    framed_ = framed;
    update();
}

void Pane::setDragHandleVisible(bool visible)
{
    if (header_)
        header_->setDragHandleVisible(visible);
}

void Pane::focusTerminal()
{
    view_->focusTerminal();
}

QString Pane::tabTitle() const
{
    const QString title = view_->terminalTitle().trimmed();
    if (!title.isEmpty())
        return title;
    if (!displayName_.isEmpty())
        return displayName_;
    return QStringLiteral("终端");
}

QString Pane::lastExitMessage() const
{
    return view_->lastExitMessage();
}

TabInfo::Kind Pane::tabKind() const
{
    if (request_.isLocal)
        return TabInfo::Local;
    return jumpNames_.isEmpty() ? TabInfo::Ssh : TabInfo::SshWithJumps;
}

TabInfo::Status Pane::tabStatus() const
{
    switch (view_->state()) {
    case TerminalView::State::Starting:
        return TabInfo::Starting;
    case TerminalView::State::Running:
        return TabInfo::Running;
    default:
        return TabInfo::Exited;
    }
}

void Pane::onViewStateChanged()
{
    updateHeaderState();
    updateConnectionBanner();
    emit stateChanged(this);
}

void Pane::onViewTitleChanged()
{
    updateHeaderState();
    emit titleChanged(this);
}

void Pane::activatePane()
{
    emit activated(this);
}

void Pane::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.fillRect(rect(), t.terminalBg);
    if (!framed_)
        return;
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF outer = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPen pen(active_ ? blend(t.borderStrong, t.textSecondary, 0.65) : t.borderStrong);
    pen.setWidthF(active_ ? 1.25 : 1.0);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(outer);
}

void Pane::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    layoutBanner();
}

} // namespace zerminal

#include "Pane.moc"
