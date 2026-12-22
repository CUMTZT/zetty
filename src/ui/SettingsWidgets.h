#pragma once

#include "core/Models.h"
#include "ui/Theme.h"

#include <QAbstractButton>
#include <QTimer>
#include <QWidget>

class QLabel;

namespace zerminal {

namespace settings_ui {

QLabel *hintLabel(const QString &text, QWidget *parent);
QLabel *sectionLabel(const QString &text, QWidget *parent);
QLabel *chipLabel(const QString &text, QWidget *parent);
QString authDisplayName(const QString &authMethod);

} // namespace settings_ui

/// Clickable theme preview card with a miniature terminal.
class ThemeCard : public QAbstractButton {
public:
    explicit ThemeCard(const Theme &previewTheme, QWidget *parent = nullptr);

    const QString &themeId() const { return previewTheme_.id; }

protected:
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    void enterEvent(QEnterEvent *event) override;
#else
    void enterEvent(QEvent *event) override;
#endif
    void leaveEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *) override;

private:
    Theme previewTheme_;
    bool hovered_ = false;
};

/// Live preview for the selected terminal font, size, line height and theme.
class FontPreviewWidget : public QWidget {
public:
    explicit FontPreviewWidget(QWidget *parent = nullptr);

    void setAppearance(const AppearanceSettings &appearance);

protected:
    void paintEvent(QPaintEvent *) override;

private:
    QTimer blink_;
    bool cursorVisible_ = true;
    AppearanceSettings appearance_;
};

} // namespace zerminal
