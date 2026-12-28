#pragma once

#include <QSize>
#include <QWidget>

class QResizeEvent;

namespace zerminal {

class HostTreeSidebar;

/// Clipping wrapper for the host tree sidebar inside the main splitter.  While
/// animating, the sidebar keeps its target layout width and the drawer clips
/// it from the right so labels and toolbars never get squeezed.
class HostTreeDrawer : public QWidget {
public:
    explicit HostTreeDrawer(QWidget *parent = nullptr);

    void setPanel(HostTreeSidebar *panel);
    void setAnimating(bool animating, int targetWidth);
    void updateTargetWidth(int targetWidth);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void layoutPanel();

    HostTreeSidebar *panel_ = nullptr;
    bool animating_ = false;
    int targetWidth_ = 0;
};

} // namespace zerminal
