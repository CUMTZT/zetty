#include "ui/MainWindow.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/Logging.h"
#include "core/SecureMemory.h"
#include "core/SessionLauncher.h"
#include "core/SftpClient.h"
#include "core/ShortcutModel.h"
#include "core/SplitTreeModel.h"
#include "core/SshEndpointKey.h"
#include "core/SshTunnelManager.h"
#include "ui/Editors.h"
#include "ui/FramedWindow.h"
#include "ui/HomePage.h"
#include "ui/IconPainter.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/SettingsDialog.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"
#include "ui/TitleBar.h"
#include "ui/TunnelDialogs.h"
#include "ui/ZDialog.h"
#include "ui/ZTabBar.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace zetty {

namespace {

constexpr int kClosedTabLimit = 5;

} // namespace

TabPage *MainWindow::currentTab() const
{
    if (currentTab_ < 0 || currentTab_ >= tabs_.size())
        return nullptr;
    return tabs_.at(currentTab_);
}

int MainWindow::indexOfTab(TabPage *page) const
{
    return tabs_.indexOf(page);
}

void MainWindow::refreshTabBar()
{
    QVector<TabInfo> infos;
    infos.reserve(tabs_.size());
    for (TabPage *page : tabs_)
        infos.append(page->tabInfo());
    titleBar_->tabBar()->setTabs(infos, currentTab_);
    updateWindowTitle();
}

void MainWindow::refreshTab(TabPage *page)
{
    const int index = indexOfTab(page);
    if (index < 0)
        return;
    titleBar_->tabBar()->updateTab(index, page->tabInfo());
    if (index == currentTab_)
        updateWindowTitle();
}

void MainWindow::updateWindowTitle()
{
    TabPage *page = currentTab();
    if (!page) {
        setWindowTitle(QStringLiteral("Zetty"));
        return;
    }
    setWindowTitle(QStringLiteral("%1 — Zetty").arg(page->tabTitle()));
}

void MainWindow::connectTab(TabPage *page)
{
    connect(page, &TabPage::splitRequested, this,
            [this, page](Pane *source, Qt::Orientation orientation, SessionRequest request) {
                onSplitRequested(page, source, orientation, request);
            });
    connect(page, &TabPage::reconnectRequested, this, &MainWindow::onReconnectRequested);
    connect(page, &TabPage::reconnectWithProxyRequested, this,
            &MainWindow::onReconnectWithProxyRequested);
    connect(page, &TabPage::reconnectWithoutProxyRequested, this,
            &MainWindow::onReconnectWithoutProxyRequested);
    connect(page, &TabPage::closeRequested, this, [this](TabPage *tab) {
        const int index = indexOfTab(tab);
        if (index >= 0)
            closeTab(index, true);
    });
    page->setCloseConfirmationHandler([this](Pane *pane) {
        if (!pane || (!pane->hasRunningProcess() && !pane->hasPendingSftpEdits()))
            return true;
        return confirmCloseSessions(QVector<Pane *>{pane}, QCoreApplication::translate("zetty", "关闭窗格"));
    });
    connect(page, &TabPage::titleChanged, this, [this](TabPage *tab) {
        refreshTab(tab);
        refreshWorkspaceStatusBar();
    });
    connect(page, &TabPage::stateChanged, this, [this](TabPage *tab) {
        refreshTab(tab);
        refreshWorkspaceStatusBar();
        scheduleSave();
    });
    connect(page, &TabPage::activePaneChanged, this,
            [this](Pane *) { refreshWorkspaceStatusBar(); });
    connect(page, &TabPage::bell, this, [this](TabPage *tab) {
        if (!tab || tab == currentTab() || tab->hasAttention())
            return;
        tab->setAttention(true);
        refreshTab(tab);
    });
}

void MainWindow::addTabPage(TabPage *page, bool select)
{
    if (!page)
        return;
    connectTab(page);
    tabs_.append(page);
    stack_->addWidget(page);
    refreshTabBar();
    if (select) {
        setCurrentTab(tabs_.size() - 1);
        scheduleSave();
    } else {
        refreshWorkspaceStatusBar();
    }
}

void MainWindow::setCurrentTab(int index)
{
    if (index < 0 || index >= tabs_.size())
        return;
    currentTab_ = index;
    stack_->setCurrentWidget(tabs_.at(index));
    titleBar_->tabBar()->setCurrentIndex(index);
    updateWindowTitle();
    refreshWorkspaceStatusBar();
    if (tabs_.at(index)->hasAttention()) {
        tabs_.at(index)->setAttention(false);
        refreshTab(tabs_.at(index));
    }
    QPointer<TabPage> guard(tabs_.at(index));
    QTimer::singleShot(0, this, [this, guard]() {
        if (guard && tabs_.value(currentTab_) == guard.data() && guard->isVisible())
            guard->focusActivePane();
    });
}

void MainWindow::moveTab(int from, int to)
{
    if (from < 0 || from >= tabs_.size() || to < 0 || to >= tabs_.size()
        || from == to) {
        return;
    }
    TabPage *current = currentTab();
    TabPage *page = tabs_.takeAt(from);
    tabs_.insert(to, page);
    currentTab_ = current ? tabs_.indexOf(current) : -1;
    refreshTabBar();
    scheduleSave();
}

void MainWindow::closeTab(int index, bool skipConfirmation)
{
    if (index < 0 || index >= tabs_.size())
        return;
    QPointer<MainWindow> self(this);
    QPointer<TabPage> target = tabs_.at(index);
    if (!target)
        return;
    if (!skipConfirmation) {
        const QVector<Pane *> busy = busyPanesInTabs(QVector<int>{index});
        if (!busy.isEmpty()
            && !confirmCloseSessions(busy, QCoreApplication::translate("zetty", "关闭标签页"))) {
            return;
        }
        if (!self || !target)
            return;
        index = self->indexOfTab(target.data());
        if (index < 0)
            return;
    }
    TabPage *page = self->tabs_.takeAt(index);
    if (!self->closing_ && page && !page->panes().isEmpty()) {
        ClosedTab closed;
        closed.layout = page->layoutState();
        closed.customTitle = page->customTitle();
        closed.activePaneIndex = page->panes().indexOf(page->activePane());
        self->closedTabs_.append(closed);
        if (self->closedTabs_.size() > kClosedTabLimit)
            self->closedTabs_.removeFirst();
    }
    const QVector<Pane *> closingPanes = page->panes();
    for (Pane *pane : closingPanes) {
        self->cancelAutoReconnect(pane, false);
        pane->shutdownSftpPanel();
        if (pane->view()) {
            pane->view()->disconnect(self.data());
            pane->view()->stopSession();
        }
        QObject::disconnect(pane, nullptr, self.data(), nullptr);
    }
    disconnect(page, nullptr, self.data(), nullptr);
    self->stack_->removeWidget(page);
    page->hide();
    page->deleteLater();
    self->pruneEphemeralProfiles();
    if (tabs_.isEmpty()) {
        showHomePage();
        scheduleSave();
        return;
    }
    const bool wasCurrent = (index == currentTab_);
    int newCurrent = wasCurrent ? qMin(index, tabs_.size() - 1)
                                : (currentTab_ > index ? currentTab_ - 1 : currentTab_);
    currentTab_ = -1;
    refreshTabBar();
    setCurrentTab(newCurrent);
    scheduleSave();
}

QVector<Pane *> MainWindow::busyPanesInTabs(const QVector<int> &indices) const
{
    QVector<Pane *> result;
    for (int index : indices) {
        if (index < 0 || index >= tabs_.size())
            continue;
        for (Pane *pane : tabs_.at(index)->panes()) {
            if (pane
                && (pane->hasRunningProcess() || pane->hasPendingSftpEdits())
                && !result.contains(pane)) {
                result.append(pane);
            }
        }
    }
    return result;
}

bool MainWindow::confirmCloseSessions(const QVector<Pane *> &panes, const QString &title)
{
    if (panes.isEmpty())
        return true;
    int running = 0;
    int editing = 0;
    for (Pane *pane : panes) {
        if (!pane)
            continue;
        if (pane->hasRunningProcess())
            ++running;
        if (pane->hasPendingSftpEdits())
            ++editing;
    }
    if (running == 0 && editing == 0)
        return true;
    QString message;
    if (panes.size() == 1) {
        if (running > 0 && editing > 0) {
            message = QCoreApplication::translate("zetty",
                "当前会话中仍有正在运行的进程和尚未上传完成的本地修改，"
                "关闭后将终止进程并放弃这些修改。");
        } else if (running > 0) {
            message = QCoreApplication::translate("zetty", "当前会话中仍有正在运行的进程，关闭后将终止该进程。");
        } else {
            message = QCoreApplication::translate("zetty",
                "当前会话中仍有尚未上传完成的本地修改，"
                "关闭后将放弃这些修改并清理临时文件。");
        }
    } else {
        if (running > 0 && editing > 0) {
            message = QCoreApplication::translate("zetty",
                "有 %1 个会话仍有正在运行的进程或尚未上传完成的本地修改，"
                "关闭后将终止进程并放弃这些修改。")
                          .arg(panes.size());
        } else if (running > 0) {
            message = QCoreApplication::translate("zetty", "有 %1 个会话仍在运行进程，关闭后将终止它们。")
                          .arg(panes.size());
        } else {
            message = QCoreApplication::translate("zetty",
                "有 %1 个会话仍有尚未上传完成的本地修改，"
                "关闭后将放弃这些修改并清理临时文件。")
                          .arg(panes.size());
        }
    }
    message += QCoreApplication::translate("zetty", "\n\n确定要关闭吗？");

    return ZDialog::confirm(this, title, message, QCoreApplication::translate("zetty", "关闭"));
}

void MainWindow::closeTabs(const QVector<int> &indices, const QString &title)
{
    QVector<int> sorted;
    for (int index : indices) {
        if (index >= 0 && index < tabs_.size() && !sorted.contains(index))
            sorted.append(index);
    }
    if (sorted.isEmpty())
        return;
    std::sort(sorted.begin(), sorted.end(), std::greater<int>());
    QPointer<MainWindow> self(this);
    QVector<QPointer<TabPage>> targets;
    for (int index : sorted)
        targets.append(tabs_.at(index));
    const QVector<Pane *> busy = busyPanesInTabs(sorted);
    if (!busy.isEmpty() && !confirmCloseSessions(busy, title))
        return;
    if (!self)
        return;
    for (const QPointer<TabPage> &target : targets) {
        if (!target)
            continue;
        const int currentIndex = self->indexOfTab(target.data());
        if (currentIndex >= 0)
            self->closeTab(currentIndex, true);
    }
}

void MainWindow::showHomePage()
{
    if (!tabs_.isEmpty() || !homePage_)
        return;
    currentTab_ = -1;
    stack_->setCurrentWidget(homePage_);
    refreshTabBar();
    refreshWorkspaceStatusBar();
    QTimer::singleShot(0, this, [this]() {
        if (tabs_.isEmpty() && homePage_ && stack_->currentWidget() == homePage_)
            homePage_->focusDefaultAction();
    });
}

void MainWindow::closeCurrentTab()
{
    if (TabPage *tab = currentTab()) {
        const int index = indexOfTab(tab);
        if (index >= 0)
            closeTab(index);
    }
}

void MainWindow::reopenClosedTab()
{
    if (closedTabs_.isEmpty())
        return;
    const ClosedTab closed = closedTabs_.takeLast();
    openTabFromLayout(closed.layout, closed.customTitle, closed.activePaneIndex,
                      currentTab() ? currentTab_ : -1,
                      QCoreApplication::translate("zetty", "无法恢复标签页"));
}

bool MainWindow::openTabFromLayout(const SessionNodeState &layout,
                                   const QString &customTitle, int activePaneIndex,
                                   int insertAfter, const QString &errorTitle)
{
    QVector<SessionRequest> requests;
    collectLeafRequests(layout, &requests);
    if (requests.isEmpty())
        return false;

    QVector<LaunchSpec> specs;
    specs.reserve(requests.size());
    for (const SessionRequest &request : requests) {
        const LaunchResult launch = createLaunch(request);
        if (!launch.ok) {
            showError(errorTitle, launch.error);
            return false;
        }
        specs.append(launch.spec);
    }

    QVector<Pane *> panes;
    panes.reserve(requests.size());
    for (const SessionRequest &request : requests)
        panes.append(createBlankPane(request));

    auto *page = new TabPage(layout, panes, stack_);
    page->setCustomTitle(customTitle);
    addTabPage(page, true);
    if (activePaneIndex >= 0 && activePaneIndex < panes.size()) {
        page->setActivePane(panes.at(activePaneIndex));
        // Remember the restored focus widget even while a menu owns focus.
        page->focusActivePane();
    }
    const int newIndex = tabs_.size() - 1;
    for (int i = 0; i < panes.size(); ++i) {
        if (specs.at(i).backend == LaunchBackend::BuiltinSsh) {
            pendingBuiltinStarts_.push_back(
                qMakePair(QPointer<Pane>(panes.at(i)), specs.at(i)));
        } else {
            panes.at(i)->startSession(specs.at(i));
        }
    }
    if (!pendingBuiltinStarts_.empty())
        startNextPendingBuiltin();
    if (insertAfter >= 0) {
        const int target = qBound(0, insertAfter + 1, tabs_.size() - 1);
        if (target != newIndex)
            moveTab(newIndex, target);
    }
    scheduleSave();
    return true;
}

void MainWindow::renameTab(int index)
{
    QPointer<MainWindow> self(this);
    QPointer<TabPage> tab = tabs_.value(index);
    if (!tab)
        return;
    const QString currentTitle =
        tab->customTitle().isEmpty() ? tab->tabTitle() : tab->customTitle();
    QString title;
    if (!requestTabTitle(currentTitle, &title, this) || !self || !tab)
        return;
    if (tab->customTitle().isEmpty() && title == tab->tabTitle())
        return;
    tab->setCustomTitle(title);
    self->refreshTab(tab);
    self->scheduleSave();
}

void MainWindow::duplicateTab(int index)
{
    TabPage *source = tabs_.value(index);
    if (!source)
        return;
    const int activePaneIndex = source->panes().indexOf(source->activePane());
    openTabFromLayout(source->layoutState(), source->customTitle(), activePaneIndex,
                      index, QCoreApplication::translate("zetty", "无法复制标签页"));
}

void MainWindow::showTabContextMenu(int index, const QPoint &globalPos)
{
    if (index < 0 || index >= tabs_.size())
        return;
    QPointer<TabPage> target = tabs_.at(index);
    if (!target)
        return;
    const auto targetIndex = [this, target]() {
        return target ? indexOfTab(target) : -1;
    };
    Pane *targetPane = target->activePane();
    const bool targetInactive =
        !targetPane || targetPane->request().isLocal;

    QMenu menu(this);
    QAction *rename = menu.addAction(QCoreApplication::translate("zetty", "重命名标签页"));
    QAction *duplicate = menu.addAction(QCoreApplication::translate("zetty", "复制标签页"));
    menu.addSeparator();
    QAction *reconnect = menu.addAction(QCoreApplication::translate("zetty", "重新连接"));
    QAction *openSftp = menu.addAction(QCoreApplication::translate("zetty", "打开 SFTP"));
    reconnect->setEnabled(targetPane != nullptr);
    openSftp->setEnabled(!targetInactive);
    if (targetInactive) {
        openSftp->setToolTip(QCoreApplication::translate("zetty", "仅 SSH 窗格可打开 SFTP"));
    }
    menu.addSeparator();
    QAction *close = menu.addAction(QCoreApplication::translate("zetty", "关闭标签页"));
    menu.addSeparator();
    QAction *closeOthers = menu.addAction(QCoreApplication::translate("zetty", "关闭其他标签页"));
    QAction *closeRight = menu.addAction(QCoreApplication::translate("zetty", "关闭右侧标签页"));
    QAction *closeLeft = menu.addAction(QCoreApplication::translate("zetty", "关闭左侧标签页"));
    closeOthers->setEnabled(tabs_.size() > 1);
    closeRight->setEnabled(index + 1 < tabs_.size());
    closeLeft->setEnabled(index > 0);

    connect(rename, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at >= 0)
            renameTab(at);
    });
    connect(duplicate, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at >= 0)
            duplicateTab(at);
    });
    connect(reconnect, &QAction::triggered, this, [this, target]() {
        if (TabPage *tab = target.data()) {
            if (Pane *pane = tab->activePane())
                onReconnectRequested(pane);
        }
    });
    connect(openSftp, &QAction::triggered, this, [this, target]() {
        if (TabPage *tab = target.data()) {
            const int at = indexOfTab(tab);
            if (at >= 0 && at != currentTab_)
                setCurrentTab(at);
            Pane *pane = tab->activePane();
            if (pane && !pane->request().isLocal)
                openSftpPanel(pane);
        }
    });
    connect(close, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at >= 0)
            closeTab(at);
    });
    connect(closeOthers, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at < 0)
            return;
        QVector<int> indices;
        for (int i = 0; i < tabs_.size(); ++i) {
            if (i != at)
                indices.append(i);
        }
        closeTabs(indices, QCoreApplication::translate("zetty", "关闭其他标签页"));
    });
    connect(closeRight, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at < 0)
            return;
        QVector<int> indices;
        for (int i = at + 1; i < tabs_.size(); ++i)
            indices.append(i);
        closeTabs(indices, QCoreApplication::translate("zetty", "关闭右侧标签页"));
    });
    connect(closeLeft, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at < 0)
            return;
        QVector<int> indices;
        for (int i = 0; i < at; ++i)
            indices.append(i);
        closeTabs(indices, QCoreApplication::translate("zetty", "关闭左侧标签页"));
    });

    menu.exec(globalPos);
}


void MainWindow::nextTab(int delta)
{
    if (tabs_.size() <= 1)
        return;
    const int count = tabs_.size();
    setCurrentTab((currentTab_ + delta + count) % count);
}

} // namespace zetty
