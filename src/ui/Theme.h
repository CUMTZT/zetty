#pragma once

#include <QColor>
#include <QFont>
#include <QObject>
#include <QString>
#include <QVector>

#include <array>

class QCoreApplication;

namespace zetty {

/// All colors used by zetty's custom-painted chrome and terminal renderer.
/// The standard Qt widgets are styled from the same values by styleSheetFor().
struct Theme {
    QString id;
    QString name;
    QString description;
    bool light = false;

    QColor windowBg;
    QColor titleBarBg;
    QColor sidebarBg;
    QColor panelBg;
    QColor headerBg;
    QColor terminalBg;
    QColor terminalFg;
    QColor terminalCursor;
    QColor border;
    QColor borderStrong;
    QColor hoverBg;
    QColor activeBg;
    QColor inputBg;
    QColor textPrimary;
    QColor textSecondary;
    QColor textMuted;
    QColor accent;
    QColor accentHover;
    QColor accentText;
    QColor selection;
    QColor danger;
    QColor success;
    QColor warning;
    std::array<QColor, 16> terminalPalette;
};

/// Returns a font based on the application UI font at a pixel size.
QFont uiFont(int pixelSize, QFont::Weight weight = QFont::Normal);

QString styleSheetFor(const Theme &theme);

class ThemeManager : public QObject {
    Q_OBJECT

public:
    static ThemeManager &instance();

    const QVector<Theme> &themes() const { return themes_; }
    const Theme &current() const;
    const Theme &byId(const QString &id) const;
    QString currentId() const { return currentId_; }

    /// Applies the theme (global style sheet + custom widget repaint signal).
    void setTheme(const QString &id);

signals:
    void themeChanged();

private:
    ThemeManager();
    QVector<Theme> themes_;
    QString currentId_;
    QString fallbackId_;
    bool applied_ = false;
};

inline const Theme &theme()
{
    return ThemeManager::instance().current();
}

/// Installs an idempotent application-wide event filter that prevents closed
/// QComboBox, QAbstractSpinBox (and its internal QLineEdit), and non-scrollbar
/// QAbstractSlider widgets from changing values on mouse wheel scroll,
/// forwarding the wheel event to parent scroll containers instead.
void installInputWheelGuard(QCoreApplication *app);

} // namespace zetty

