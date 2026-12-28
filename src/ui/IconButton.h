#pragma once

#include "ui/IconPainter.h"

#include <QAbstractButton>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
class QEnterEvent;
#endif
#include <QSize>

namespace zerminal {

/// Compact square icon button used throughout the custom-painted chrome.
class IconButton : public QAbstractButton {
    Q_OBJECT

public:
    enum class Variant {
        Normal,
        TitleBar,
        Danger,
        Close,
    };

    explicit IconButton(IconType icon, Variant variant = Variant::Normal,
                        const QSize &buttonSize = QSize(30, 30), QWidget *parent = nullptr);

    void setIconType(IconType icon);
    IconType iconType() const { return icon_; }
    void setActive(bool active) { active_ = active; update(); }
    bool isActive() const { return active_; }
    void setIconColorOverride(const QColor &color) { colorOverride_ = color; hasColorOverride_ = true; update(); }
    QSize sizeHint() const override { return size_; }

protected:
    void paintEvent(QPaintEvent *event) override;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    void enterEvent(QEnterEvent *event) override;
#else
    void enterEvent(QEvent *event) override;
#endif
    void leaveEvent(QEvent *event) override;

private:
    IconType icon_;
    Variant variant_;
    QSize size_;
    bool hovered_ = false;
    bool active_ = false;
    bool hasColorOverride_ = false;
    QColor colorOverride_;
};

} // namespace zerminal

