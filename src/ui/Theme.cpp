#include "ui/Theme.h"

#include <QAbstractScrollArea>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QLineEdit>
#include <QPalette>
#include <QPointer>
#include <QProcess>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleHints>
#include <QTimer>
#include <QWheelEvent>

namespace zetty {

namespace {

QColor col(const char *hex)
{
    return QColor(QString::fromLatin1(hex));
}

Theme makeTabbyDark()
{
    // Tabby's "Tabby Default" color scheme: neutral dark gray chrome, blue
    // primary accent (palette color 4) and the full colorful ANSI palette.
    Theme t;
    t.id = QStringLiteral("tabby-dark");
    t.name = QStringLiteral("Tabby Dark");
    t.description = QCoreApplication::translate("zetty", "Tabby 默认配色，中性深灰与蓝色高亮");
    t.windowBg = col("#171717");
    t.titleBarBg = col("#0D0D0D");
    t.sidebarBg = col("#151515");
    t.panelBg = col("#1F1F1F");
    t.headerBg = col("#171717");
    t.terminalBg = col("#171717");
    t.terminalFg = col("#CACACA");
    t.terminalCursor = col("#BBBBBB");
    t.border = col("#242424");
    t.borderStrong = col("#333333");
    t.hoverBg = col("#232323");
    t.activeBg = col("#2B2B2B");
    t.inputBg = col("#111111");
    t.textPrimary = col("#E8E8E8");
    t.textSecondary = col("#B3B3B3");
    t.textMuted = col("#777777");
    t.accent = col("#5DA9F6");
    t.accentHover = col("#7BB8FF");
    t.accentText = col("#0D0D0D");
    t.selection = col("#5DA9F6");
    t.danger = col("#FF615A");
    t.success = col("#B1E969");
    t.warning = col("#EBD99C");
    t.terminalPalette = {
        col("#000000"), col("#FF615A"), col("#B1E969"), col("#EBD99C"),
        col("#5DA9F6"), col("#E86AFF"), col("#82FFF7"), col("#DEDACF"),
        col("#313131"), col("#F58C80"), col("#DDF88F"), col("#EEE5B2"),
        col("#A5C7FF"), col("#DDAAFF"), col("#B7FFF9"), col("#FFFFFF"),
    };
    return t;
}

Theme makeMidnight()
{
    Theme t;
    t.id = QStringLiteral("midnight");
    t.name = QCoreApplication::translate("zetty", "午夜蓝");
    t.description = QCoreApplication::translate("zetty", "冷静的蓝紫色调");
    t.windowBg = col("#0f1218");
    t.titleBarBg = col("#12151c");
    t.sidebarBg = col("#141821");
    t.panelBg = col("#1a1f2b");
    t.headerBg = col("#181d28");
    t.terminalBg = col("#0c0f14");
    t.terminalFg = col("#d7deee");
    t.terminalCursor = col("#7aa2f7");
    t.border = col("#252c3b");
    t.borderStrong = col("#343d50");
    t.hoverBg = col("#1f2634");
    t.activeBg = col("#283146");
    t.inputBg = col("#0f131b");
    t.textPrimary = col("#e8edf8");
    t.textSecondary = col("#a0abc3");
    t.textMuted = col("#6b7891");
    t.accent = col("#7aa2f7");
    t.accentHover = col("#93b6ff");
    t.accentText = col("#0b1020");
    t.selection = col("#7aa2f7");
    t.danger = col("#f7768e");
    t.success = col("#9ece6a");
    t.warning = col("#e0af68");
    t.terminalPalette = {
        col("#15161e"), col("#f7768e"), col("#9ece6a"), col("#e0af68"),
        col("#7aa2f7"), col("#bb9af7"), col("#7dcfff"), col("#c0caf5"),
        col("#414868"), col("#f7768e"), col("#9ece6a"), col("#e0af68"),
        col("#7aa2f7"), col("#bb9af7"), col("#7dcfff"), col("#c0caf5"),
    };
    return t;
}

Theme makeTokyoNight()
{
    Theme t;
    t.id = QStringLiteral("tokyo-night");
    t.name = QStringLiteral("Tokyo Night");
    t.description = QCoreApplication::translate("zetty", "高对比蓝紫，适合长时间编码");
    t.windowBg = col("#16161e");
    t.titleBarBg = col("#1a1b26");
    t.sidebarBg = col("#16161e");
    t.panelBg = col("#1f2335");
    t.headerBg = col("#1b1e2e");
    t.terminalBg = col("#1a1b26");
    t.terminalFg = col("#c0caf5");
    t.terminalCursor = col("#7aa2f7");
    t.border = col("#2f3549");
    t.borderStrong = col("#3b4261");
    t.hoverBg = col("#24283b");
    t.activeBg = col("#292e42");
    t.inputBg = col("#15161e");
    t.textPrimary = col("#c0caf5");
    t.textSecondary = col("#9aa5ce");
    t.textMuted = col("#565f89");
    t.accent = col("#7aa2f7");
    t.accentHover = col("#89b4fa");
    t.accentText = col("#16161e");
    t.selection = col("#7aa2f7");
    t.danger = col("#f7768e");
    t.success = col("#9ece6a");
    t.warning = col("#e0af68");
    t.terminalPalette = {
        col("#15161e"), col("#f7768e"), col("#9ece6a"), col("#e0af68"),
        col("#7aa2f7"), col("#bb9af7"), col("#7dcfff"), col("#a9b1d6"),
        col("#414868"), col("#f7768e"), col("#9ece6a"), col("#e0af68"),
        col("#7aa2f7"), col("#bb9af7"), col("#7dcfff"), col("#c0caf5"),
    };
    return t;
}

Theme makeOneDark()
{
    Theme t;
    t.id = QStringLiteral("one-dark");
    t.name = QStringLiteral("One Dark");
    t.description = QCoreApplication::translate("zetty", "Atom 经典配色，柔和且耐看");
    t.windowBg = col("#21252b");
    t.titleBarBg = col("#282c34");
    t.sidebarBg = col("#21252b");
    t.panelBg = col("#2c313a");
    t.headerBg = col("#2b3038");
    t.terminalBg = col("#282c34");
    t.terminalFg = col("#abb2bf");
    t.terminalCursor = col("#61afef");
    t.border = col("#3a404a");
    t.borderStrong = col("#4b5263");
    t.hoverBg = col("#313742");
    t.activeBg = col("#3b4250");
    t.inputBg = col("#1f2329");
    t.textPrimary = col("#e5e9f0");
    t.textSecondary = col("#abb2bf");
    t.textMuted = col("#6f7785");
    t.accent = col("#61afef");
    t.accentHover = col("#7cc0f7");
    t.accentText = col("#161a1f");
    t.selection = col("#61afef");
    t.danger = col("#e06c75");
    t.success = col("#98c379");
    t.warning = col("#e5c07b");
    t.terminalPalette = {
        col("#282c34"), col("#e06c75"), col("#98c379"), col("#e5c07b"),
        col("#61afef"), col("#c678dd"), col("#56b6c2"), col("#abb2bf"),
        col("#5c6370"), col("#e06c75"), col("#98c379"), col("#e5c07b"),
        col("#61afef"), col("#c678dd"), col("#56b6c2"), col("#ffffff"),
    };
    return t;
}

Theme makeDracula()
{
    Theme t;
    t.id = QStringLiteral("dracula");
    t.name = QStringLiteral("Dracula");
    t.description = QCoreApplication::translate("zetty", "个性鲜明的紫粉配色");
    t.windowBg = col("#21222c");
    t.titleBarBg = col("#282a36");
    t.sidebarBg = col("#21222c");
    t.panelBg = col("#282a36");
    t.headerBg = col("#2a2c38");
    t.terminalBg = col("#282a36");
    t.terminalFg = col("#f8f8f2");
    t.terminalCursor = col("#bd93f9");
    t.border = col("#44475a");
    t.borderStrong = col("#565a72");
    t.hoverBg = col("#343746");
    t.activeBg = col("#3b3e51");
    t.inputBg = col("#1e1f29");
    t.textPrimary = col("#f8f8f2");
    t.textSecondary = col("#c0c2d5");
    t.textMuted = col("#6272a4");
    t.accent = col("#bd93f9");
    t.accentHover = col("#cba6ff");
    t.accentText = col("#1e1f29");
    t.selection = col("#bd93f9");
    t.danger = col("#ff5555");
    t.success = col("#50fa7b");
    t.warning = col("#f1fa8c");
    t.terminalPalette = {
        col("#21222c"), col("#ff5555"), col("#50fa7b"), col("#f1fa8c"),
        col("#bd93f9"), col("#ff79c6"), col("#8be9fd"), col("#f8f8f2"),
        col("#6272a4"), col("#ff6e6e"), col("#69ff94"), col("#ffffa5"),
        col("#d6acff"), col("#ff92df"), col("#a4ffff"), col("#ffffff"),
    };
    return t;
}

Theme makeNord()
{
    Theme t;
    t.id = QStringLiteral("nord");
    t.name = QStringLiteral("Nord");
    t.description = QCoreApplication::translate("zetty", "低饱和北极蓝，安静克制");
    t.windowBg = col("#242933");
    t.titleBarBg = col("#2e3440");
    t.sidebarBg = col("#292e39");
    t.panelBg = col("#2e3440");
    t.headerBg = col("#2b303b");
    t.terminalBg = col("#2e3440");
    t.terminalFg = col("#d8dee9");
    t.terminalCursor = col("#88c0d0");
    t.border = col("#3b4252");
    t.borderStrong = col("#4c566a");
    t.hoverBg = col("#353c4a");
    t.activeBg = col("#3d4658");
    t.inputBg = col("#262b35");
    t.textPrimary = col("#eceff4");
    t.textSecondary = col("#d8dee9");
    t.textMuted = col("#7b88a1");
    t.accent = col("#88c0d0");
    t.accentHover = col("#9fd5e3");
    t.accentText = col("#1e252f");
    t.selection = col("#88c0d0");
    t.danger = col("#bf616a");
    t.success = col("#a3be8c");
    t.warning = col("#ebcb8b");
    t.terminalPalette = {
        col("#3b4252"), col("#bf616a"), col("#a3be8c"), col("#ebcb8b"),
        col("#81a1c1"), col("#b48ead"), col("#88c0d0"), col("#e5e9f0"),
        col("#4c566a"), col("#bf616a"), col("#a3be8c"), col("#ebcb8b"),
        col("#81a1c1"), col("#b48ead"), col("#8fbcbb"), col("#eceff4"),
    };
    return t;
}

Theme makeDaylight()
{
    Theme t;
    t.id = QStringLiteral("daylight");
    t.name = QCoreApplication::translate("zetty", "日光");
    t.description = QCoreApplication::translate("zetty", "明亮浅色主题，适合日间办公");
    t.light = true;
    t.windowBg = col("#F8F9FB");
    t.titleBarBg = col("#f7f9fc");
    t.sidebarBg = col("#f3f6fb");
    t.panelBg = col("#ffffff");
    t.headerBg = col("#f8fafc");
    t.terminalBg = col("#ffffff");
    t.terminalFg = col("#1f2430");
    t.terminalCursor = col("#156F67");
    t.border = col("#dce2ed");
    t.borderStrong = col("#c5cede");
    t.hoverBg = col("#e9edf5");
    t.activeBg = col("#DDEEEB");
    t.inputBg = col("#ffffff");
    t.textPrimary = col("#1f2430");
    t.textSecondary = col("#566176");
    t.textMuted = col("#697588");
    t.accent = col("#156F67");
    t.accentHover = col("#0E6059");
    t.accentText = col("#ffffff");
    t.selection = col("#156F67");
    t.danger = col("#d6455d");
    t.success = col("#2f9e62");
    t.warning = col("#b7791f");
    t.terminalPalette = {
        col("#1f2430"), col("#d6455d"), col("#2f9e62"), col("#b7791f"),
        col("#156F67"), col("#8f5bd7"), col("#1d9bb5"), col("#d9dee8"),
        col("#7c8699"), col("#e8667a"), col("#4bb77b"), col("#d49a33"),
        col("#5e86ff"), col("#a777ea"), col("#3bb8cf"), col("#f8faff"),
    };
    return t;
}

QString cssColor(const QColor &color)
{
    if (color.alpha() == 255)
        return color.name(QColor::HexRgb);
    return QStringLiteral("rgba(%1, %2, %3, %4%)")
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .arg(qRound(color.alphaF() * 100.0));
}

QColor mix(const QColor &a, const QColor &b, qreal amount)
{
    QColor result;
    result.setRedF(a.redF() * (1.0 - amount) + b.redF() * amount);
    result.setGreenF(a.greenF() * (1.0 - amount) + b.greenF() * amount);
    result.setBlueF(a.blueF() * (1.0 - amount) + b.blueF() * amount);
    result.setAlphaF(a.alphaF() * (1.0 - amount) + b.alphaF() * amount);
    return result;
}

} // namespace

QFont uiFont(int pixelSize, QFont::Weight weight)
{
    QFont font = qApp ? QApplication::font() : QFont();
    font.setPixelSize(pixelSize);
    font.setWeight(weight);
    return font;
}

QString styleSheetFor(const Theme &t)
{
    const QString muted = cssColor(t.textMuted);
    const QString primary = cssColor(t.textPrimary);
    const QString secondary = cssColor(t.textSecondary);
    const QString accent = cssColor(t.accent);
    const QString accentHover = cssColor(t.accentHover);
    const QString accentText = cssColor(t.accentText);
    const QString border = cssColor(t.border);
    const QString borderStrong = cssColor(t.borderStrong);
    const QString hoverBg = cssColor(t.hoverBg);
    const QString activeBg = cssColor(t.activeBg);
    const QString inputBg = cssColor(t.inputBg);
    const QString panelBg = cssColor(t.panelBg);
    const QString windowBg = cssColor(t.windowBg);
    const QString sidebarBg = cssColor(t.sidebarBg);
    const QString danger = cssColor(t.danger);
    const QString dangerSoft = cssColor(QColor(t.danger.red(), t.danger.green(), t.danger.blue(), 28));
    const QString accentSoft = cssColor(mix(t.panelBg, t.accent, t.light ? 0.11 : 0.13));
    const QString arrowDown = t.light ? QStringLiteral(":/icons/chevron-down-light.png")
                                      : QStringLiteral(":/icons/chevron-down.png");
    const QString arrowUp = t.light ? QStringLiteral(":/icons/chevron-up-light.png")
                                    : QStringLiteral(":/icons/chevron-up.png");

    QString qss;
    qss += QStringLiteral(
        "QDialog, QMessageBox { background: %1; }\n"
        "QLabel { color: %2; background: transparent; }\n"
        "QLabel[role=\"hint\"] { color: %3; font-size: 12px; }\n"
        "QLabel[role=\"subtitle\"] { color: %4; font-size: 12px; }\n"
        "QLabel[role=\"title\"] { color: %2; font-size: 21px; font-weight: 600; }\n"
        "QLabel[role=\"section\"] { color: %4; font-size: 13px; font-weight: 600; }\n"
        "QLabel[role=\"menuGroup\"] { color: %3; font-size: 11px; font-weight: 600; }\n"
        "QLabel[role=\"fieldLabel\"] { color: %4; font-size: 12px; }\n"
        "QLabel[role=\"danger\"] { color: %5; }\n"
        "QLabel[role=\"warning\"] { color: %6; }\n"
        "QLabel[role=\"success\"] { color: %7; }\n")
        .arg(cssColor(t.windowBg), primary, muted, secondary, danger,
             cssColor(t.warning), cssColor(t.success));

    qss += QStringLiteral(
        "QWidget#dialogFrame { background: %1; border: 1px solid %2; }\n"
        "QLabel[role=\"dialogTitle\"] { color: %3; font-size: 15px; font-weight: 600; }\n")
        .arg(cssColor(t.windowBg), borderStrong, primary);

    qss += QStringLiteral(
        "QFrame[role=\"card\"], QFrame[role=\"rowCard\"] { background: %1; border: 1px solid %2; border-radius: 9px; }\n"
        "QLabel[role=\"chip\"] { background: %3; color: %4; border-radius: 6px; padding: 3px 8px; font-size: 11px; font-weight: 600; }\n"
        "QLabel[role=\"keycap\"] { background: %1; color: %5; border: 1px solid %6; border-radius: 6px; padding: 3px 7px; font-size: 11px; font-weight: 600; }\n"
        "QWidget#settingsNav { background: %7; border: none; border-right: 1px solid %2; }\n"
        "QWidget#terminalSearchBar { background: %1; border-bottom: 1px solid %2; }\n")
        .arg(panelBg, border, accentSoft, accent, primary, borderStrong, sidebarBg);

    qss += QStringLiteral(
        "QPushButton {\n"
        "  background: %1; color: %2; border: 1px solid %3;\n"
        "  border-radius: 6px; padding: 7px 16px; min-height: 18px;\n"
        "  font-size: 13px;\n"
        "}\n"
        "QPushButton:hover { background: %4; border-color: %5; }\n"
        "QPushButton:pressed { background: %6; }\n"
        "QPushButton:focus { outline: none; border-color: %7; }\n"
        "QPushButton:disabled { color: %8; background: %9; border-color: %3; }\n"
        "QPushButton[role=\"primary\"] { background: %7; color: %10; border-color: %7; font-weight: 600; }\n"
        "QPushButton[role=\"primary\"]:hover { background: %11; border-color: %11; }\n"
        "QPushButton[role=\"primary\"]:pressed { background: %7; }\n"
        "QPushButton[role=\"primary\"]:disabled { background: %4; color: %8; border-color: %3; }\n"
        "QPushButton[role=\"primarySmall\"] { background: %7; color: %10; border-color: %7; font-weight: 600; padding: 3px 12px; min-height: 16px; border-radius: 6px; font-size: 12px; }\n"
        "QPushButton[role=\"primarySmall\"]:hover { background: %11; border-color: %11; }\n"
        "QPushButton[role=\"ghost\"] { background: transparent; border-color: transparent; color: %12; }\n"
        "QPushButton[role=\"ghost\"]:hover { background: %4; border-color: transparent; color: %2; }\n"
        "QPushButton[role=\"danger\"] { background: transparent; color: %15; border-color: %3; }\n"
        "QPushButton[role=\"danger\"]:hover { background: %13; border-color: %15; }\n"
        "QPushButton[role=\"small\"] { padding: 4px 10px; min-height: 16px; border-radius: 6px; font-size: 12px; }\n"
        "QPushButton[role=\"nav\"] {\n"
        "  text-align: left; padding: 9px 12px; border-radius: 7px;\n"
        "  background: transparent; border: 1px solid transparent; color: %12; font-weight: 500;\n"
        "}\n"
        "QPushButton[role=\"nav\"]:hover { background: %4; color: %2; }\n"
        "QPushButton[role=\"nav\"]:checked { background: %14; color: %7; border-color: transparent; font-weight: 600; }\n")
        .arg(panelBg, primary, border, hoverBg, borderStrong, activeBg, accent, muted,
             windowBg)
        .arg(accentText, accentHover, secondary, dangerSoft, accentSoft, danger);

    qss += QStringLiteral(
        "QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox {\n"
        "  background: %1; color: %2; border: 1px solid %3; border-radius: 6px;\n"
        "  padding: 6px 10px; min-height: 20px; font-size: 13px;\n"
        "  selection-background-color: %4; selection-color: %5;\n"
        "}\n"
        "QLineEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover, QComboBox:hover { border-color: %6; }\n"
        "QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus { border-color: %4; }\n"
        "QLineEdit:disabled, QSpinBox:disabled, QComboBox:disabled { color: %7; }\n"
        "QComboBox { padding-right: 30px; }\n"
        "QComboBox::drop-down { border: none; width: 28px; }\n"
        "QComboBox::down-arrow { image: url(%8); width: 12px; height: 12px; }\n"
        "QComboBox QAbstractItemView {\n"
        "  background: %9; color: %2; border: 1px solid %3; border-radius: 6px;\n"
        "  padding: 4px; outline: 0; selection-background-color: %10; selection-color: %2;\n"
        "}\n"
        "QSpinBox::up-button, QDoubleSpinBox::up-button {\n"
        "  subcontrol-origin: border; subcontrol-position: top right; width: 24px;\n"
        "  background: transparent; border: none; margin-top: 2px; margin-right: 3px;\n"
        "}\n"
        "QSpinBox::down-button, QDoubleSpinBox::down-button {\n"
        "  subcontrol-origin: border; subcontrol-position: bottom right; width: 24px;\n"
        "  background: transparent; border: none; margin-bottom: 2px; margin-right: 3px;\n"
        "}\n"
        "QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url(%11); width: 10px; height: 10px; }\n"
        "QSpinBox::down-arrow, QDoubleSpinBox::down-arrow { image: url(%12); width: 10px; height: 10px; }\n")
        .arg(inputBg, primary, border, accent, accentText, borderStrong, muted, arrowDown,
             panelBg)
        .arg(activeBg, arrowUp, arrowDown);

    qss += QStringLiteral(
        "QCheckBox { spacing: 9px; color: %1; background: transparent; font-size: 13px; }\n"
        "QCheckBox::indicator {\n"
        "  width: 15px; height: 15px; border: 1px solid %2; border-radius: 5px; background: %3;\n"
        "}\n"
        "QCheckBox::indicator:hover { border-color: %4; }\n"
        "QCheckBox::indicator:checked { background: %4; border-color: %4; image: url(:/icons/check.png); }\n"
        "QCheckBox::indicator:disabled { background: %5; border-color: %2; }\n"
        "QListWidget, QListView#sftpTransferQueueList {\n"
        "  background: %6; color: %1; border: 1px solid %7; border-radius: 9px;\n"
        "  padding: 5px; outline: 0; font-size: 13px;\n"
        "}\n"
        "QListWidget::item, QListView#sftpTransferQueueList::item { padding: 8px 9px; border-radius: 6px; }\n"
        "QListWidget::item:hover, QListView#sftpTransferQueueList::item:hover { background: %8; }\n"
        "QListWidget::item:selected, QListView#sftpTransferQueueList::item:selected { background: %9; color: %1; }\n"
        "QListWidget::indicator {\n"
        "  width: 15px; height: 15px; border: 1px solid %10; border-radius: 5px; background: %6;\n"
        "}\n"
        "QListWidget::indicator:checked { background: %4; border-color: %4; image: url(:/icons/check.png); }\n")
        .arg(primary, borderStrong, inputBg, accent, sidebarBg, inputBg, border, hoverBg,
             activeBg)
        .arg(borderStrong);

    qss += QStringLiteral(
        "QScrollBar:vertical { background: transparent; width: 10px; margin: 2px 1px; }\n"
        "QScrollBar::handle:vertical {\n"
        "  background: %1; min-height: 30px; border-radius: 4px; margin: 0 2px;\n"
        "}\n"
        "QScrollBar::handle:vertical:hover { background: %2; }\n"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }\n"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }\n"
        "QScrollBar:horizontal { background: transparent; height: 10px; margin: 1px 2px; }\n"
        "QScrollBar::handle:horizontal {\n"
        "  background: %1; min-width: 30px; border-radius: 4px; margin: 2px 0;\n"
        "}\n"
        "QScrollBar::handle:horizontal:hover { background: %2; }\n"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }\n"
        "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: transparent; }\n"
        "QScrollArea { border: none; background: transparent; }\n"
        "QAbstractScrollArea::corner { background: transparent; }\n"
        "QSplitter { background: transparent; }\n"
        "QSplitter::handle { background: transparent; }\n"
        "QToolTip {\n"
        "  background: %3; color: %4; border: 1px solid %5;\n"
        "  padding: 5px 8px; border-radius: 6px; font-size: 12px;\n"
        "}\n"
        "QMenu {\n"
        "  background: %3; color: %4; border: 1px solid %5; border-radius: 9px; padding: 6px;\n"
        "}\n"
        "QMenu::item {\n"
        "  padding: 7px 26px 7px 12px; border-radius: 6px; background: transparent; font-size: 13px;\n"
        "}\n"
        "QMenu::item:selected { background: %6; }\n"
        "QMenu::item:disabled { color: %7; }\n"
        "QMenu::separator { height: 1px; background: %5; margin: 5px 8px; }\n")
        .arg(borderStrong, secondary, panelBg, primary, border, hoverBg, muted);

    qss += QStringLiteral(
        "QPushButton#paneSftpButton {\n"
        "  background: transparent; border: none; color: %1; padding: 2px 6px;\n"
        "  min-height: 0; font-size: 12px; border-radius: 6px;\n"
        "}\n"
        "QPushButton#paneSftpButton:hover {\n"
        "  background: %2; color: %3;\n"
        "}\n")
        .arg(secondary, hoverBg, primary);

    qss += QStringLiteral(
        "QPushButton#paneSftpButton[panelOpen=\"true\"] { background: %3; color: %4; }\n"
        "QWidget#dialogFooter { border-top: 1px solid %5; }\n"
        "QComboBox QLineEdit { padding: 0; border: none; background: transparent; }\n"
        "QFileDialog QTreeView, QFileDialog QListView { border: 1px solid %5; border-radius: 6px; padding: 5px; }\n"
        "QFileDialog QTreeView::item, QFileDialog QListView::item { padding: 4px; }\n"
        "QFileDialog QHeaderView::section { background: %2; color: %1; border: none; padding: 6px; }\n"
        "QFileDialog QToolButton { background: transparent; border: none; border-radius: 5px; padding: 4px; }\n"
        "QFileDialog QToolButton:hover { background: %2; }\n")
        .arg(secondary, hoverBg, accentSoft, accent, border);

    qss += QStringLiteral(
        "QWidget#homePage { background: %1; }\n"
        "QFrame#homeActions {\n"
        "  background: %2; border: 1px solid %3; border-radius: 10px;\n"
        "}\n"
        "QPushButton[role=\"homeAction\"] {\n"
        "  background: transparent; border: 1px solid transparent; border-radius: 7px;\n"
        "  color: %4; padding: 16px 14px; text-align: left; font-size: 14px;\n"
        "}\n"
        "QPushButton[role=\"homeAction\"]:hover { background: %5; color: %4; }\n"
        "QPushButton[role=\"homeAction\"]:pressed { background: %6; }\n"
        "QPushButton[role=\"homeFooterLink\"] {\n"
        "  background: %2; border: 1px solid %3; border-radius: 8px;\n"
        "  color: %7; padding: 8px 12px; min-height: 16px; font-size: 12px;\n"
        "}\n"
        "QPushButton[role=\"homeFooterLink\"]:hover { background: %5; color: %4; }\n"
        "QFrame#homeFooter { background: %8; border-top: 1px solid %3; }\n")
        .arg(windowBg, panelBg, border, primary, hoverBg, activeBg, muted, sidebarBg);

    qss += QStringLiteral(
        "QLabel#homeTitle { color: %1; }\n"
        "QPushButton[role=\"homeAction\"]:focus { border-color: %1; }\n"
        "QPushButton[role=\"homeFooterLink\"]:focus { border-color: %1; }\n")
        .arg(cssColor(t.textSecondary));

    qss += QStringLiteral(
        "QLineEdit[shortcutConflict=\"true\"] { border-color: %1; }\n")
        .arg(cssColor(t.danger));
    return qss;
}

namespace {

bool paletteLooksDark(const QPalette &palette)
{
    const QColor window = palette.color(QPalette::Window);
    const int luminance = (window.red() * 299 + window.green() * 587 + window.blue() * 114) / 1000;
    return luminance < 128;
}

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
QString readGsetting(const QString &schema, const QString &key)
{
    static const QString gsettingsExe = QStandardPaths::findExecutable(QStringLiteral("gsettings"));
    if (gsettingsExe.isEmpty())
        return QString();
    QProcess proc;
    proc.start(gsettingsExe, {QStringLiteral("get"), schema, key});
    if (!proc.waitForFinished(150) || proc.exitStatus() != QProcess::NormalExit
        || proc.exitCode() != 0) {
        return QString();
    }
    QString out = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    if (out.size() >= 2 && out.startsWith(QLatin1Char('\'')) && out.endsWith(QLatin1Char('\'')))
        out = out.mid(1, out.size() - 2);
    return out.toLower();
}

int detectLinuxPrefersDark()
{
    // UKUI / Kylin desktop style.
    const QString ukui = readGsetting(QStringLiteral("org.ukui.style"),
                                      QStringLiteral("style-name"));
    if (!ukui.isEmpty()) {
        if (ukui.contains(QLatin1String("dark")) || ukui.contains(QLatin1String("black")))
            return 1;
        if (ukui.contains(QLatin1String("default")) || ukui.contains(QLatin1String("light"))
            || ukui.contains(QLatin1String("white"))) {
            return 0;
        }
    }
    // GNOME / freedesktop color-scheme.
    const QString colorScheme = readGsetting(QStringLiteral("org.gnome.desktop.interface"),
                                             QStringLiteral("color-scheme"));
    if (colorScheme == QLatin1String("prefer-dark"))
        return 1;
    if (colorScheme == QLatin1String("prefer-light") || colorScheme == QLatin1String("default"))
        return 0;
    // Fallback to GTK theme name heuristic.
    const QString gtkTheme = readGsetting(QStringLiteral("org.gnome.desktop.interface"),
                                          QStringLiteral("gtk-theme"));
    if (!gtkTheme.isEmpty())
        return (gtkTheme.contains(QLatin1String("dark"))
                || gtkTheme.contains(QLatin1String("noir"))) ? 1 : 0;
    return -1;
}
#endif

} // namespace

ThemeManager::ThemeManager()
{
    themes_ = {makeTabbyDark(), makeMidnight(), makeTokyoNight(), makeOneDark(),
               makeDracula(), makeNord(), makeDaylight()};
    fallbackId_ = themes_.first().id;
    lightFallbackId_ = QStringLiteral("daylight");
    requestedId_ = fallbackId_;
    currentId_ = fallbackId_;
    lastSystemDark_ = systemPrefersDark();
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (qApp) {
        if (QStyleHints *hints = QGuiApplication::styleHints()) {
            connect(hints, &QStyleHints::colorSchemeChanged, this, [this]() {
                if (!isSystemThemeId(requestedId_))
                    return;
                const QString resolved = resolveThemeId(requestedId_);
                if (resolved != currentId_)
                    applyResolvedTheme(resolved);
            });
        }
    }
#endif
}

QString ThemeManager::systemThemeId()
{
    return QStringLiteral("system");
}

bool ThemeManager::isSystemThemeId(const QString &id)
{
    return id.compare(QLatin1String("system"), Qt::CaseInsensitive) == 0;
}

void ThemeManager::captureInitialPalette(const QPalette &palette)
{
    initialPalette_ = palette;
    hasInitialPalette_ = true;
}

bool ThemeManager::systemPrefersDark() const
{
    if (systemDarkOverride_ == 1)
        return true;
    if (systemDarkOverride_ == 0)
        return false;

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (qApp) {
        if (QStyleHints *hints = QGuiApplication::styleHints()) {
            const Qt::ColorScheme scheme = hints->colorScheme();
            if (scheme == Qt::ColorScheme::Dark)
                return true;
            if (scheme == Qt::ColorScheme::Light)
                return false;
        }
    }
#endif

#if defined(Q_OS_WIN)
    const QSettings personalize(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
        QSettings::NativeFormat);
    return personalize.value(QStringLiteral("AppsUseLightTheme"), 1).toInt() == 0;
#elif defined(Q_OS_MACOS)
    const QSettings settings(
        QDir::homePath() + QStringLiteral("/Library/Preferences/.GlobalPreferences.plist"),
        QSettings::NativeFormat);
    const QString style = settings.value(QStringLiteral("AppleInterfaceStyle")).toString();
    if (!style.isEmpty())
        return style.compare(QLatin1String("Dark"), Qt::CaseInsensitive) == 0;
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    if (qApp && QGuiApplication::platformName() != QLatin1String("offscreen")) {
        const int linuxPref = detectLinuxPrefersDark();
        if (linuxPref >= 0)
            return linuxPref == 1;
    }
#endif

    if (hasInitialPalette_)
        return paletteLooksDark(initialPalette_);
    if (qApp)
        return paletteLooksDark(qApp->palette());
    return true;
}

QString ThemeManager::resolveThemeId(const QString &id) const
{
    if (isSystemThemeId(id))
        return systemPrefersDark() ? fallbackId_ : lightFallbackId_;
    for (const Theme &t : themes_) {
        if (t.id == id)
            return id;
    }
    return fallbackId_;
}

void ThemeManager::setSystemDarkOverrideForTesting(int state)
{
    systemDarkOverride_ = state;
    if (isSystemThemeId(requestedId_)) {
        const QString resolved = resolveThemeId(requestedId_);
        if (resolved != currentId_)
            applyResolvedTheme(resolved);
    }
}

ThemeManager &ThemeManager::instance()
{
    static ThemeManager manager;
    return manager;
}

const Theme &ThemeManager::current() const
{
    return byId(currentId_);
}

const Theme &ThemeManager::byId(const QString &id) const
{
    const QString resolved = resolveThemeId(id);
    for (const Theme &t : themes_) {
        if (t.id == resolved)
            return t;
    }
    return themes_.first();
}

void ThemeManager::setTheme(const QString &id)
{
    requestedId_ = isSystemThemeId(id) ? systemThemeId() : resolveThemeId(id);
    const QString resolved = resolveThemeId(requestedId_);
    updateSystemThemeWatcher();
    applyResolvedTheme(resolved);
}

void ThemeManager::applyResolvedTheme(const QString &resolvedId)
{
    if (applied_ && resolvedId == currentId_)
        return;
    currentId_ = resolvedId;

    if (qApp) {
        qApp->setStyleSheet(styleSheetFor(current()));
        const Theme &t = current();
        QPalette palette = qApp->palette();
        palette.setColor(QPalette::Window, t.windowBg);
        palette.setColor(QPalette::WindowText, t.textPrimary);
        palette.setColor(QPalette::Base, t.inputBg);
        palette.setColor(QPalette::AlternateBase, t.panelBg);
        palette.setColor(QPalette::Text, t.textPrimary);
        palette.setColor(QPalette::Button, t.panelBg);
        palette.setColor(QPalette::ButtonText, t.textPrimary);
        palette.setColor(QPalette::Highlight, t.accent);
        palette.setColor(QPalette::HighlightedText, t.accentText);
        palette.setColor(QPalette::ToolTipBase, t.panelBg);
        palette.setColor(QPalette::ToolTipText, t.textPrimary);
        palette.setColor(QPalette::PlaceholderText, t.textMuted);
        qApp->setPalette(palette);
        applied_ = true;
    }
    emit themeChanged(); // notify custom-painted widgets that theme values changed
}

void ThemeManager::updateSystemThemeWatcher()
{
    const bool followSystem = isSystemThemeId(requestedId_);
    if (!followSystem || !qApp || QGuiApplication::platformName() == QLatin1String("offscreen")) {
        if (systemWatchTimer_)
            systemWatchTimer_->stop();
        return;
    }
    lastSystemDark_ = systemPrefersDark();
    if (!systemWatchTimer_) {
        systemWatchTimer_ = new QTimer(this);
        systemWatchTimer_->setInterval(3000);
        connect(systemWatchTimer_, &QTimer::timeout, this, [this]() {
            if (!isSystemThemeId(requestedId_)) {
                systemWatchTimer_->stop();
                return;
            }
            const bool dark = systemPrefersDark();
            if (dark != lastSystemDark_) {
                lastSystemDark_ = dark;
                applyResolvedTheme(dark ? fallbackId_ : lightFallbackId_);
            }
        });
        connect(qApp, &QCoreApplication::aboutToQuit, systemWatchTimer_, &QTimer::stop);
    }
    if (!systemWatchTimer_->isActive())
        systemWatchTimer_->start();
}

namespace {

class InputWheelGuard final : public QObject {
public:
    explicit InputWheelGuard(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (!event || event->type() != QEvent::Wheel || forwarding_)
            return QObject::eventFilter(watched, event);

        auto *widget = qobject_cast<QWidget *>(watched);
        if (!widget)
            return QObject::eventFilter(watched, event);

        QWidget *targetParent = nullptr;
        if (qobject_cast<QComboBox *>(widget) != nullptr) {
            targetParent = widget->parentWidget();
        } else if (qobject_cast<QAbstractSpinBox *>(widget) != nullptr) {
            targetParent = widget->parentWidget();
        } else if (qobject_cast<QLineEdit *>(widget) != nullptr) {
            if (auto *spin = qobject_cast<QAbstractSpinBox *>(widget->parentWidget()))
                targetParent = spin->parentWidget();
        } else if (qobject_cast<QAbstractSlider *>(widget) != nullptr
                   && qobject_cast<QScrollBar *>(widget) == nullptr) {
            targetParent = widget->parentWidget();
        } else {
            return QObject::eventFilter(watched, event);
        }

        auto *wheel = static_cast<QWheelEvent *>(event);
        if (targetParent) {
            QWidget *scrollTarget = targetParent;
            for (QWidget *w = targetParent; w; w = w->parentWidget()) {
                if (auto *area = qobject_cast<QAbstractScrollArea *>(w)) {
                    scrollTarget = area->viewport() ? area->viewport() : static_cast<QWidget *>(area);
                    break;
                }
            }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPointF localPos = widget->mapTo(scrollTarget, wheel->position().toPoint());
            QWheelEvent forwarded(localPos, wheel->globalPosition(),
                                  wheel->pixelDelta(), wheel->angleDelta(),
                                  wheel->buttons(), wheel->modifiers(),
                                  wheel->phase(), wheel->inverted(),
                                  wheel->source());
#else
            const QPointF localPos = widget->mapTo(scrollTarget, wheel->pos());
            QWheelEvent forwarded(localPos, wheel->globalPosF(),
                                  wheel->pixelDelta(), wheel->angleDelta(),
                                  wheel->delta(), wheel->orientation(),
                                  wheel->buttons(), wheel->modifiers(),
                                  wheel->phase(), wheel->source(),
                                  wheel->inverted());
#endif
            forwarding_ = true;
            QCoreApplication::sendEvent(scrollTarget, &forwarded);
            forwarding_ = false;
            wheel->setAccepted(forwarded.isAccepted());
            return true;
        }
        wheel->ignore();
        return true;
    }

private:
    bool forwarding_ = false;
};

QPointer<InputWheelGuard> g_wheelGuard;

} // namespace

void installInputWheelGuard(QCoreApplication *app)
{
    if (!app)
        return;
    if (g_wheelGuard) {
        if (g_wheelGuard->parent() == app)
            return;
        app->removeEventFilter(g_wheelGuard);
        delete g_wheelGuard.data();
    }
    g_wheelGuard = new InputWheelGuard(app);
    app->installEventFilter(g_wheelGuard);
}

} // namespace zetty
