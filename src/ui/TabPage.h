#pragma once

#include "core/Models.h"
#include "ui/Pane.h"

#include <QVector>
#include <QWidget>

#include <functional>

class QSplitter;
class QVBoxLayout;

namespace zerminal {

class PaneDropOverlay;

/// A tab's content: a tree of split panes. Splits use QSplitter internally and
/// support arbitrary nesting of horizontal (side-by-side) and vertical
/// (top/bottom) arrangements.
class TabPage : public QWidget {
    Q_OBJECT

public:
    explicit TabPage(Pane *firstPane, QWidget *parent = nullptr);
    /// Builds a split tree from a saved layout. Leaves are consumed in
    /// depth-first order from orderedPanes. Panes should already exist.
    TabPage(const SessionNodeState &layout, const QVector<Pane *> &orderedPanes,
            QWidget *parent = nullptr);
    ~TabPage() override;

    Pane *activePane() const { return activePane_; }
    QString tabTitle() const;
    TabInfo tabInfo() const;
    bool hasAttention() const { return attention_; }
    void setAttention(bool attention) { attention_ = attention; }
    QVector<Pane *> panes() const { return panes_; }
    SessionNodeState layoutState() const;
    QString customTitle() const { return customTitle_; }
    void setCustomTitle(const QString &title);

    void insertPane(Pane *target, Pane *newPane, Qt::Orientation orientation);
    void closePane(Pane *pane);
    bool isPaneMaximized() const { return maximizedPane_ != nullptr; }
    Pane *maximizedPane() const { return maximizedPane_; }
    void togglePaneMaximize(Pane *pane = nullptr);
    /// Sets a callback invoked before a pane is closed. Returning false
    /// cancels the close (used to confirm running foreground processes).
    void setCloseConfirmationHandler(std::function<bool(Pane *)> handler)
    {
        closeConfirmationHandler_ = std::move(handler);
    }
    void setActivePane(Pane *pane);
    void focusActivePane();
    void focusPaneInDirection(Qt::ArrowType direction);
    void applySettings(const AppearanceSettings &appearance, const TerminalSettings &terminal);

signals:
    void splitRequested(Pane *source, Qt::Orientation orientation, SessionRequest request);
    void closeRequested(TabPage *tab);
    void reconnectRequested(Pane *pane);
    void reconnectWithProxyRequested(Pane *pane);
    void reconnectWithoutProxyRequested(Pane *pane);
    void titleChanged(TabPage *tab);
    void stateChanged(TabPage *tab);
    void activePaneChanged(Pane *pane);
    void bell(TabPage *tab);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    struct DropZone {
        Pane *target = nullptr;
        Qt::Orientation orientation = Qt::Horizontal;
        bool after = false;
        QRect paneRect;
        QRect zoneRect;
    };

    void initialize(Pane *firstPane);
    void attachPane(Pane *pane);
    void updatePaneFrames();
    void onPaneActivated(Pane *pane);
    void beginPaneDrag(Pane *source, const QPoint &globalPos);
    void updatePaneDrag(const QPoint &globalPos);
    void endPaneDrag(const QPoint &globalPos);
    void buildDropZones(Pane *source);
    int dropZoneIndexAt(const QPoint &globalPos) const;
    void insertPaneRelative(Pane *target, Pane *newPane, Qt::Orientation orientation,
                            bool after);
    void detachPaneFromTree(Pane *pane);
    void movePaneRelative(Pane *source, Pane *target, Qt::Orientation orientation,
                          bool after);
    void maximizePane(Pane *pane);
    void restorePaneMaximize();
    void collectMaximizeSplitters(QWidget *widget);
    Pane *nearestPane(Pane *target) const;
    QWidget *buildTree(const SessionNodeState &node, const QVector<Pane *> &orderedPanes,
                       int *index);
    bool serializeWidget(QWidget *widget, SessionNodeState *out) const;
    static Pane *firstPaneOf(QWidget *widget);
    static void configureSplitter(QSplitter *splitter);

    QVBoxLayout *layout_ = nullptr;
    QWidget *rootWidget_ = nullptr;
    QVector<Pane *> panes_;
    Pane *activePane_ = nullptr;
    Pane *maximizedPane_ = nullptr;
    QVector<QSplitter *> maximizeSplitters_;
    QVector<QVector<int>> maximizeSizes_;
    QVector<QWidget *> maximizeHiddenBranches_;
    bool attention_ = false;
    QString customTitle_;
    PaneDropOverlay *dropOverlay_ = nullptr;
    Pane *dragSource_ = nullptr;
    std::function<bool(Pane *)> closeConfirmationHandler_;
    QVector<DropZone> dropZones_;
    int activeDropZone_ = -1;
};

} // namespace zerminal
