#include "ui/MainWindow.h"

#include "ui/WorkspaceStatusBar.h"
#include "ui/WorkspaceToolBar.h"

#include <QtGlobal>

namespace zerminal {

namespace {
constexpr int kZoomDeltaMin = -4;
constexpr int kZoomDeltaMax = 12;
constexpr int kZoomComfortMinFont = 9;
constexpr int kZoomComfortMaxFont = 32;
} // namespace

AppearanceSettings MainWindow::displayAppearance() const
{
    AppearanceSettings appearance = data_.appearance;
    appearance.fontSize = effectiveFontSize();
    return appearance;
}

int MainWindow::effectiveFontSize() const
{
    const int base = qBound(8, data_.appearance.fontSize, 48);
    if (zoomDelta_ == 0)
        return base;
    const int minSize = qMin(kZoomComfortMinFont, base);
    const int maxSize = qMax(kZoomComfortMaxFont, base);
    return qBound(minSize, base + zoomDelta_, maxSize);
}

int MainWindow::zoomPercent() const
{
    const int base = qBound(8, data_.appearance.fontSize, 48);
    if (base <= 0)
        return 100;
    const int effective = effectiveFontSize();
    return qMax(1, qRound(100.0 * effective / base));
}

void MainWindow::applyDisplayAppearance()
{
    const AppearanceSettings appearance = displayAppearance();
    for (TabPage *tab : tabs_) {
        if (tab)
            tab->applySettings(appearance, data_.terminal);
    }
}

void MainWindow::applyChromeVisibility()
{
    if (workspaceToolBar_)
        workspaceToolBar_->setVisible(data_.appearance.showToolBar);
    if (workspaceStatusBar_)
        workspaceStatusBar_->setVisible(data_.appearance.showStatusBar);
}

void MainWindow::refreshWorkspaceToolBar()
{
    if (!workspaceToolBar_)
        return;
    TabPage *tab = currentTab();
    Pane *pane = tab ? tab->activePane() : nullptr;
    WorkspaceToolBar::State state;
    state.hasActivePane = tab && pane;
    state.activePaneRemote = pane && !pane->request().isLocal;
    state.sftpOpen = pane && pane->isSftpPanelOpen();
    state.canReconnect = state.hasActivePane;
    state.canDuplicate = tab != nullptr;
    state.canSearch = state.hasActivePane;
    workspaceToolBar_->setState(state);
}

void MainWindow::zoomFont(int delta)
{
    const int next = qBound(kZoomDeltaMin, zoomDelta_ + delta, kZoomDeltaMax);
    if (next == zoomDelta_)
        return;
    zoomDelta_ = next;
    applyDisplayAppearance();
    refreshWorkspaceStatusBar();
    refreshWorkspaceToolBar();
}

void MainWindow::resetFontSize()
{
    if (zoomDelta_ == 0)
        return;
    zoomDelta_ = 0;
    applyDisplayAppearance();
    refreshWorkspaceStatusBar();
    refreshWorkspaceToolBar();
}

} // namespace zerminal
