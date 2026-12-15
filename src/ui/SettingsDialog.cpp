#include "ui/SettingsDialog.h"

#include "core/QtCompat.h"
#include "ui/ShortcutUtils.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEnterEvent>
#endif

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/CredentialVault.h"
#include "ui/Editors.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"
#include "ui_SettingsAppearancePage.h"
#include "ui_SettingsTerminalPage.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>

#include <algorithm>
#include <cmath>

namespace zerminal {

namespace {

QLabel *fieldLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "fieldLabel");
    return label;
}

QLabel *hintLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "hint");
    label->setWordWrap(true);
    return label;
}

QLabel *sectionLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "section");
    return label;
}

QLabel *chipLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "chip");
    label->setAlignment(Qt::AlignCenter);
    label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return label;
}

QColor withAlpha(const QColor &color, int alpha)
{
    return QColor(color.red(), color.green(), color.blue(), alpha);
}

QString authDisplayName(const QString &authMethod)
{
    const QString auth = ConfigStore::normalizedAuthMethod(authMethod);
    if (auth == QLatin1String("password"))
        return QStringLiteral("密码认证");
    if (auth == QLatin1String("publickey"))
        return QStringLiteral("公钥认证");
    if (auth == QLatin1String("agent"))
        return QStringLiteral("SSH Agent");
    return QStringLiteral("自动认证");
}

} // namespace

/// Clickable theme preview card with a miniature terminal.
class ThemeCard : public QAbstractButton {
public:
    explicit ThemeCard(const Theme &previewTheme, QWidget *parent = nullptr)
        : QAbstractButton(parent)
        , previewTheme_(previewTheme)
    {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
        setFixedSize(216, 132);
        setAccessibleName(previewTheme.name);
        setToolTip(previewTheme.description);
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
                [this]() { update(); });
    }

    const QString &themeId() const { return previewTheme_.id; }

protected:
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    void enterEvent(QEnterEvent *event) override
#else
    void enterEvent(QEvent *event) override
#endif
    {
        hovered_ = true;
        update();
        QAbstractButton::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        hovered_ = false;
        update();
        QAbstractButton::leaveEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        const Theme &ui = theme();
        const Theme &p = previewTheme_;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRectF card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath cardPath;
        cardPath.addRoundedRect(card, 12.0, 12.0);
        painter.fillPath(cardPath, ui.panelBg);

        const QRectF preview(10.0, 10.0, width() - 20.0, 70.0);
        QPainterPath previewPath;
        previewPath.addRoundedRect(preview, 8.0, 8.0);
        painter.save();
        painter.setClipPath(previewPath);
        painter.fillRect(preview, p.terminalBg);

        const QColor promptColor = p.accent;
        const QColor fgColor = p.terminalFg;
        QFont mono(QStringLiteral("JetBrains Mono"));
        mono.setPixelSize(11);
        painter.setFont(mono);
        const QFontMetricsF fm(mono);
        const qreal baseX = preview.left() + 11.0;
        qreal x = baseX;
        painter.setPen(promptColor);
        painter.drawText(QPointF(x, preview.top() + 23.0), QStringLiteral(">"));
        x += fm.horizontalAdvance(QStringLiteral(">")); 
        painter.setPen(fgColor);
        painter.drawText(QPointF(x, preview.top() + 23.0), QStringLiteral(" git status"));

        // A little syntax-colored "code" made of rounded bars.
        const struct {
            qreal x;
            qreal width;
            int colorIndex;
        } bars[] = {
            {0.0, 34.0, 2},
            {42.0, 20.0, 3},
            {70.0, 44.0, 4},
            {122.0, 24.0, 5},
            {0.0, 22.0, 6},
            {30.0, 48.0, 8},
            {86.0, 30.0, 2},
            {124.0, 40.0, 7},
        };
        int barRow = 0;
        for (int i = 0; i < 8; ++i) {
            if (i == 4)
                barRow = 1;
            const qreal bx = baseX + bars[i].x;
            const qreal by = preview.top() + 35.0 + barRow * 17.0;
            if (bx + bars[i].width > preview.right() - 10.0)
                continue;
            painter.setPen(Qt::NoPen);
            painter.setBrush(p.terminalPalette[static_cast<size_t>(bars[i].colorIndex)]);
            painter.drawRoundedRect(QRectF(bx, by, bars[i].width, 5.0), 2.5, 2.5);
        }
        painter.restore();
        painter.setPen(QPen(p.border, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(previewPath);

        painter.setFont(uiFont(13, QFont::DemiBold));
        painter.setPen(ui.textPrimary);
        const QFontMetricsF nameMetrics(uiFont(13, QFont::DemiBold));
        painter.drawText(QRectF(11.0, 83.0, width() - 22.0, 20.0),
                         Qt::AlignVCenter | Qt::AlignLeft,
                         nameMetrics.elidedText(p.name, Qt::ElideRight, width() - 22.0));
        const QFont descFont = uiFont(11);
        painter.setFont(descFont);
        painter.setPen(ui.textMuted);
        const QFontMetricsF descMetrics(descFont);
        painter.drawText(QRectF(11.0, 103.0, width() - 22.0, 18.0),
                         Qt::AlignVCenter | Qt::AlignLeft,
                         descMetrics.elidedText(p.description, Qt::ElideRight, width() - 22.0));

        QColor borderColor = isChecked() ? ui.accent : (hovered_ ? ui.borderStrong : ui.border);
        QPen borderPen(borderColor);
        borderPen.setWidthF(isChecked() ? 2.0 : 1.0);
        painter.setPen(borderPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(cardPath);

        if (isChecked()) {
            const QPointF center(card.right() - 21.0, card.top() + 21.0);
            painter.setPen(Qt::NoPen);
            painter.setBrush(ui.accent);
            painter.drawEllipse(center, 9.0, 9.0);
            paintIcon(painter, QRectF(center.x() - 5.5, center.y() - 5.5, 11.0, 11.0),
                      IconType::Check, ui.accentText, 2.1);
        }
    }

private:
    Theme previewTheme_;
    bool hovered_ = false;
};

/// Live preview for the selected terminal font, size, line height and theme.
class FontPreviewWidget : public QWidget {
public:
    explicit FontPreviewWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(132);
    }

    void setAppearance(const AppearanceSettings &appearance)
    {
        appearance_ = appearance;
        QFont font(appearance_.fontFamily);
        font.setPixelSize(qBound(8, appearance_.fontSize, 48));
        const QFontMetricsF fm(font);
        const qreal lineHeight = qMax<qreal>(fm.height(), std::ceil(fm.height() * qBound(1.0, appearance_.lineHeight, 2.0)));
        const int wanted = static_cast<int>(lineHeight * 3.0 + 28.0);
        setFixedHeight(qBound(118, wanted, 250));
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const Theme &t = ThemeManager::instance().byId(appearance_.themeId);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath path;
        path.addRoundedRect(r, 9.0, 9.0);
        painter.save();
        painter.setClipPath(path);
        painter.fillRect(r, t.terminalBg);

        QFont font(appearance_.fontFamily);
        font.setPixelSize(qBound(8, appearance_.fontSize, 48));
        const QFontMetricsF fm(font);
        const qreal lineHeight = qMax<qreal>(fm.height(), std::ceil(fm.height() * qBound(1.0, appearance_.lineHeight, 2.0)));
        const qreal left = 14.0;
        const qreal baseline = 12.0 + fm.ascent() + (lineHeight - fm.height()) / 2.0;
        auto drawSegments = [&](qreal y, const QVector<QPair<QString, QColor>> &segments,
                                const QFont &useFont, int limit) {
            painter.setFont(useFont);
            const QFontMetricsF curMetrics(useFont);
            qreal x = left;
            for (const auto &segment : segments) {
                if (limit > 0 && x > limit)
                    break;
                painter.setPen(segment.second);
                painter.drawText(QPointF(x, y), segment.first);
                x += curMetrics.horizontalAdvance(segment.first);
            }
        };

        const qreal rightLimit = width() - 10.0;
        const QColor fg = t.terminalFg;
        QFont bold = font;
        bold.setBold(true);

        drawSegments(baseline, {
            {QStringLiteral("# zerminal · 字体与主题预览"), t.terminalPalette[8]},
        }, font, static_cast<int>(rightLimit));
        drawSegments(baseline + lineHeight, {
            {QStringLiteral("dev@zerminal"), t.terminalPalette[2]},
            {QStringLiteral(":"), fg},
            {QStringLiteral("~"), t.terminalPalette[4]},
            {QStringLiteral("$ "), fg},
            {QStringLiteral("echo "), t.terminalPalette[10]},
            {QStringLiteral("\"你好，世界\""), t.terminalPalette[3]},
        }, bold, static_cast<int>(rightLimit));
        drawSegments(baseline + lineHeight * 2.0, {
            {QStringLiteral("fn "), t.terminalPalette[5]},
            {QStringLiteral("main"), t.terminalPalette[4]},
            {QStringLiteral("() -> "), fg},
            {QStringLiteral("Result"), t.terminalPalette[3]},
            {QStringLiteral("<()>"), fg},
            {QStringLiteral(" { "), fg},
            {QStringLiteral("true"), t.terminalPalette[2]},
            {QStringLiteral(" }"), fg},
        }, font, static_cast<int>(rightLimit));
        painter.restore();
        painter.setPen(QPen(t.border, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    }

private:
    AppearanceSettings appearance_;
};

SettingsDialog::SettingsDialog(const AppConfigData &config, CredentialVault *vault,
                               const QString &configDir, QWidget *parent, const QString &initialPage)
    : ZDialog(QStringLiteral("设置"), parent)
    , data_(config)
    , vault_(vault)
    , configDir_(configDir)
{
    setFixedSize(1020, 704);
    bodyLayout()->setContentsMargins(0, 0, 0, 0);
    bodyLayout()->setSpacing(0);

    auto *nav = new QWidget(this);
    nav->setObjectName(QStringLiteral("settingsNav"));
    nav->setFixedWidth(196);
    auto *navLayout = new QVBoxLayout(nav);
    navLayout->setContentsMargins(12, 16, 12, 12);
    navLayout->setSpacing(4);

    pages_ = new QStackedWidget(this);
    pages_->setStyleSheet(QStringLiteral("QStackedWidget { background: transparent; }"));

    QWidget *appearanceContent = buildAppearancePage();
    QWidget *terminalContent = buildTerminalPage();
    QWidget *hostsContent = buildHostsPage();
    QWidget *jumpsContent = buildJumpsPage();
    QWidget *vaultContent = buildVaultPage();
    QWidget *shortcutsContent = buildShortcutsPage();

    const QVector<QPair<QString, QScrollArea *>> builtPages = {
        {QStringLiteral("appearance"), wrapPage(appearanceContent)},
        {QStringLiteral("terminal"), wrapPage(terminalContent)},
        {QStringLiteral("hosts"), wrapPage(hostsContent)},
        {QStringLiteral("jumps"), wrapPage(jumpsContent)},
        {QStringLiteral("vault"), wrapPage(vaultContent)},
        {QStringLiteral("shortcuts"), wrapPage(shortcutsContent)},
    };
    for (const auto &entry : builtPages) {
        pageIds_.append(entry.first);
        pages_->addWidget(entry.second);
    }

    const QVector<QPair<QString, IconType>> navItems = {
        {QStringLiteral("外观"), IconType::Palette},
        {QStringLiteral("终端与启动"), IconType::Terminal},
        {QStringLiteral("SSH 主机"), IconType::Server},
        {QStringLiteral("跳板机"), IconType::Shield},
        {QStringLiteral("密码保险库"), IconType::Vault},
        {QStringLiteral("快捷键与关于"), IconType::Keyboard},
    };
    for (int i = 0; i < navItems.size(); ++i) {
        QPushButton *button = makeNavButton(navItems.at(i).first, navItems.at(i).second, i);
        navLayout->addWidget(button);
        navButtons_.append(button);
    }
    navLayout->addStretch(1);
    navLayout->addWidget(hintLabel(QStringLiteral("zerminal %1").arg(QStringLiteral(ZERMINAL_VERSION_STRING)),
                                   nav));

    auto *bodyRow = new QWidget(this);
    auto *bodyRowLayout = new QHBoxLayout(bodyRow);
    bodyRowLayout->setContentsMargins(0, 0, 0, 0);
    bodyRowLayout->setSpacing(0);
    bodyRowLayout->addWidget(nav);
    bodyRowLayout->addWidget(pages_, 1);
    bodyLayout()->addWidget(bodyRow);

    footerLayout()->setContentsMargins(22, 10, 22, 18);
    auto *cancel = new QPushButton(QStringLiteral("取消"), this);
    cancel->setProperty("role", "ghost");
    cancel->setAutoDefault(false);
    auto *saveButton = new QPushButton(QStringLiteral("保存并应用"), this);
    saveButton->setProperty("role", "primary");
    saveButton->setDefault(true);
    footerLayout()->addStretch(1);
    footerLayout()->addWidget(cancel);
    footerLayout()->addWidget(saveButton);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(saveButton, &QPushButton::clicked, this, &SettingsDialog::save);

    rebuildHosts();
    rebuildJumps();
    rebuildVault();

    int initialIndex = 0;
    if (!initialPage.isEmpty()) {
        const int found = pageIds_.indexOf(initialPage);
        if (found >= 0)
            initialIndex = found;
    }
    pages_->setCurrentIndex(initialIndex);
    if (initialIndex < navButtons_.size()) {
        navButtons_.at(initialIndex)->setChecked(true);
        navButtons_.at(initialIndex)->setFocus();
    }
    updateFontPreview();
}

QPushButton *SettingsDialog::makeNavButton(const QString &text, IconType icon, int pageIndex)
{
    auto *button = new QPushButton(text, this);
    button->setProperty("role", "nav");
    button->setCheckable(true);
    button->setAutoExclusive(true);
    button->setAutoDefault(false);
    button->setIcon(makeIcon(icon, theme().textSecondary, 18));
    button->setIconSize(QSize(18, 18));
    connect(button, &QPushButton::clicked, this, [this, pageIndex]() {
        pages_->setCurrentIndex(pageIndex);
        if (pageIds_.value(pageIndex) == QLatin1String("vault"))
            rebuildVault();
    });
    return button;
}

QScrollArea *SettingsDialog::wrapPage(QWidget *content)
{
    auto *scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setStyleSheet(QStringLiteral(
        "QScrollArea { background: transparent; border: none; }"
        "QScrollArea > QWidget > QWidget { background: transparent; }"));
    scroll->viewport()->setAutoFillBackground(false);
    content->setAttribute(Qt::WA_TranslucentBackground, true);
    scroll->setWidget(content);
    return scroll;
}

QWidget *SettingsDialog::makePage(const QString &title, const QString &subtitle,
                                  QVBoxLayout **outLayout)
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(26, 20, 26, 24);
    layout->setSpacing(12);
    auto *titleLabel = new QLabel(title, page);
    titleLabel->setProperty("role", "title");
    layout->addWidget(titleLabel);
    layout->addWidget(hintLabel(subtitle, page));
    if (outLayout)
        *outLayout = layout;
    return page;
}

QFrame *SettingsDialog::makeCard(QWidget *parent)
{
    auto *frame = new QFrame(parent);
    frame->setProperty("role", "card");
    frame->setFrameShape(QFrame::NoFrame);
    return frame;
}

QWidget *SettingsDialog::buildAppearancePage()
{
    auto *page = new QWidget(this);
    Ui::SettingsAppearancePage ui;
    ui.setupUi(page);

    auto *themeGrid = new QGridLayout(ui.themeCardsHost);
    themeGrid->setContentsMargins(0, 0, 0, 0);
    themeGrid->setHorizontalSpacing(12);
    themeGrid->setVerticalSpacing(12);
    themeGrid->setColumnStretch(3, 1);
    themeCards_.clear();
    const QVector<Theme> &themes = ThemeManager::instance().themes();
    for (int i = 0; i < themes.size(); ++i) {
        auto *card = new ThemeCard(themes.at(i), ui.themeCardsHost);
        themeCards_.append(card);
        themeGrid->addWidget(card, i / 3, i % 3);
        card->setChecked(themes.at(i).id == data_.appearance.themeId);
        connect(card, &QAbstractButton::clicked, this, [this, card, id = themes.at(i).id]() {
            data_.appearance.themeId = id;
            for (ThemeCard *other : themeCards_)
                other->setChecked(other == card);
            updateFontPreview();
        });
    }

    QStringList families;
    for (const QString &family : availableFontFamilies()) {
        if (isFixedPitchFont(family))
            families.append(family);
    }
    families.sort(Qt::CaseInsensitive);
    if (!families.contains(data_.appearance.fontFamily))
        families.prepend(data_.appearance.fontFamily);
    ui.fontFamilyCombo->addItems(families);
    ui.fontFamilyCombo->setCurrentIndex(
        qMax(0, ui.fontFamilyCombo->findText(data_.appearance.fontFamily)));
    ui.fontSizeSpin->setValue(data_.appearance.fontSize);
    ui.lineHeightSpin->setValue(data_.appearance.lineHeight);
    ui.cursorStyleCombo->addItem(QStringLiteral("方块"), QStringLiteral("block"));
    ui.cursorStyleCombo->addItem(QStringLiteral("竖线"), QStringLiteral("bar"));
    ui.cursorStyleCombo->addItem(QStringLiteral("下划线"), QStringLiteral("underline"));
    ui.cursorStyleCombo->setCurrentIndex(qMax(
        0, ui.cursorStyleCombo->findData(
               ConfigStore::cursorStyleToString(data_.appearance.cursorStyle))));
    ui.cursorBlinkCheck->setChecked(data_.appearance.cursorBlink);
    ui.fontGrid->setColumnStretch(1, 1);
    ui.fontGrid->setColumnStretch(3, 1);

    fontPreview_ = new FontPreviewWidget(ui.fontPreviewHost);
    auto *previewLayout = new QVBoxLayout(ui.fontPreviewHost);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->setSpacing(0);
    previewLayout->addWidget(fontPreview_);

    connect(ui.fontFamilyCombo, &QComboBox::currentTextChanged, this,
            [this](const QString &family) {
                data_.appearance.fontFamily = family;
                updateFontPreview();
            });
    connect(ui.fontSizeSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int size) {
                data_.appearance.fontSize = size;
                updateFontPreview();
            });
    connect(ui.lineHeightSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double height) {
                data_.appearance.lineHeight = height;
                updateFontPreview();
            });
    connect(ui.cursorStyleCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, combo = ui.cursorStyleCombo](int) {
                data_.appearance.cursorStyle =
                    ConfigStore::cursorStyleFromString(combo->currentData().toString());
            });
    connect(ui.cursorBlinkCheck, &QCheckBox::toggled, this, [this](bool checked) {
        data_.appearance.cursorBlink = checked;
    });
    return page;
}

QWidget *SettingsDialog::buildTerminalPage()
{
    auto *page = new QWidget(this);
    Ui::SettingsTerminalPage ui;
    ui.setupUi(page);

    ui.shellEdit->setText(data_.terminal.shell);
    ui.workingDirectoryEdit->setText(data_.terminal.workingDirectory);
    ui.scrollbackSpin->setValue(data_.terminal.scrollbackLines);
    ui.copyOnSelectCheck->setChecked(data_.terminal.copyOnSelect);
    ui.restoreSessionCheck->setChecked(data_.session.restoreOnStartup);
    ui.autoReconnectCheck->setChecked(data_.session.autoReconnectSsh);
    ui.autoReconnectCheck->setEnabled(data_.session.restoreOnStartup);
    ui.connectTimeoutSpin->setValue(data_.ssh.connectTimeout);
    ui.keepAliveCheck->setChecked(data_.ssh.keepAlive);

    connect(ui.shellEdit, &QLineEdit::textChanged, this,
            [this](const QString &text) { data_.terminal.shell = text.trimmed(); });
    connect(ui.workingDirectoryEdit, &QLineEdit::textChanged, this,
            [this](const QString &text) { data_.terminal.workingDirectory = text.trimmed(); });
    connect(ui.scrollbackSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.terminal.scrollbackLines = value; });
    connect(ui.copyOnSelectCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.terminal.copyOnSelect = checked; });
    QCheckBox *autoReconnectCheck = ui.autoReconnectCheck;
    connect(ui.restoreSessionCheck, &QCheckBox::toggled, this,
            [this, autoReconnectCheck](bool checked) {
                data_.session.restoreOnStartup = checked;
                autoReconnectCheck->setEnabled(checked);
            });
    connect(ui.autoReconnectCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.session.autoReconnectSsh = checked; });
    connect(ui.connectTimeoutSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.ssh.connectTimeout = value; });
    connect(ui.keepAliveCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.ssh.keepAlive = checked; });
    return page;
}

QWidget *SettingsDialog::buildHostsPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("SSH 主机"),
                             QStringLiteral("管理可快速打开的 SSH 连接；每个主机可选择 OpenSSH 或内置 SSH 后端，并配置跳板机链。"),
                             &layout);
    auto *actions = new QWidget(page);
    auto *actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->addStretch(1);
    auto *add = new QPushButton(QStringLiteral("新建 SSH 主机"), actions);
    add->setProperty("role", "primarySmall");
    add->setAutoDefault(false);
    actionsLayout->addWidget(add);
    connect(add, &QPushButton::clicked, this, &SettingsDialog::addProfile);
    layout->addWidget(actions);
    hostsContainer_ = new QWidget(page);
    hostsLayout_ = new QVBoxLayout(hostsContainer_);
    hostsLayout_->setContentsMargins(0, 0, 0, 0);
    hostsLayout_->setSpacing(8);
    layout->addWidget(hostsContainer_);
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::buildJumpsPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("跳板机"),
                             QStringLiteral("维护可复用的跳板机（堡垒机）。SSH 主机可以按顺序组合多个跳板机构成多级跳板链。"),
                             &layout);
    auto *actions = new QWidget(page);
    auto *actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->addStretch(1);
    auto *add = new QPushButton(QStringLiteral("新建跳板机"), actions);
    add->setProperty("role", "primarySmall");
    add->setAutoDefault(false);
    actionsLayout->addWidget(add);
    connect(add, &QPushButton::clicked, this, &SettingsDialog::addJumpHost);
    layout->addWidget(actions);
    jumpsContainer_ = new QWidget(page);
    jumpsLayout_ = new QVBoxLayout(jumpsContainer_);
    jumpsLayout_->setContentsMargins(0, 0, 0, 0);
    jumpsLayout_->setSpacing(8);
    layout->addWidget(jumpsContainer_);
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::buildVaultPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("密码保险库"),
                             QStringLiteral("内置 SSH 使用的密码与密钥口令保存在本机加密保险库中，以主密码解锁。主密码本身不会被保存。"),
                             &layout);
    vaultContainer_ = new QWidget(page);
    vaultLayout_ = new QVBoxLayout(vaultContainer_);
    vaultLayout_->setContentsMargins(0, 0, 0, 0);
    vaultLayout_->setSpacing(10);
    layout->addWidget(vaultContainer_);
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::buildShortcutsPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("快捷键与关于"),
                             QStringLiteral("常用键盘快捷键以及版本、配置位置和字体许可信息。"),
                             &layout);
    layout->addWidget(sectionLabel(QStringLiteral("键盘快捷键"), page));
    QFrame *shortcutCard = makeCard(page);
    auto *grid = new QGridLayout(shortcutCard);
    grid->setContentsMargins(16, 14, 16, 14);
    grid->setHorizontalSpacing(18);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(1, 1);

#ifdef Q_OS_MACOS
    const QString nextTabKey =
        QKeySequence(Qt::META | Qt::Key_Tab).toString(QKeySequence::NativeText);
    const QString previousTabKey =
        QKeySequence(Qt::META | Qt::SHIFT | Qt::Key_Tab).toString(QKeySequence::NativeText);
    const struct {
        QStringList keys;
        QString description;
    } shortcuts[] = {
        {{shortcutText(QStringLiteral("Ctrl+T")), shortcutText(QStringLiteral("Ctrl+Shift+T"))},
         QStringLiteral("新建本地终端")},
        {{shortcutText(QStringLiteral("Ctrl+W"))}, QStringLiteral("关闭当前标签页")},
        {{shortcutText(QStringLiteral("Ctrl+Shift+W"))},
         QStringLiteral("关闭当前窗格（仅剩一个窗格时关闭标签页）")},
        {{shortcutText(QStringLiteral("Ctrl+Shift+E"))},
         QStringLiteral("向右分割窗格（左右分屏）")},
        {{shortcutText(QStringLiteral("Ctrl+Shift+O"))},
         QStringLiteral("向下分割窗格（上下分屏）")},
        {{QStringLiteral("⇧⌘方向键")}, QStringLiteral("按方向切换窗格焦点")},
        {{nextTabKey, previousTabKey, shortcutText(QStringLiteral("Ctrl+Shift+]")),
          shortcutText(QStringLiteral("Ctrl+Shift+["))},
         QStringLiteral("切换到下一个 / 上一个标签页")},
        {{shortcutText(QStringLiteral("Ctrl+,"))}, QStringLiteral("打开设置")},
        {{shortcutText(QStringLiteral("Ctrl+=")), shortcutText(QStringLiteral("Ctrl+-")),
          shortcutText(QStringLiteral("Ctrl+0"))},
         QStringLiteral("放大 / 缩小 / 重置终端字体")},
        {{shortcutText(QStringLiteral("Ctrl+C")), shortcutText(QStringLiteral("Ctrl+V")),
          shortcutText(QStringLiteral("Ctrl+Shift+C")), shortcutText(QStringLiteral("Ctrl+Shift+V"))},
         QStringLiteral("复制 / 粘贴")},
    };
#else
    const struct {
        QStringList keys;
        QString description;
    } shortcuts[] = {
        {{QStringLiteral("Ctrl+Shift+T")}, QStringLiteral("新建本地终端")},
        {{QStringLiteral("Ctrl+Shift+W")}, QStringLiteral("关闭当前窗格（仅剩一个窗格时关闭标签页）")},
        {{QStringLiteral("Ctrl+Shift+E")}, QStringLiteral("向右分割窗格（左右分屏）")},
        {{QStringLiteral("Ctrl+Shift+O")}, QStringLiteral("向下分割窗格（上下分屏）")},
        {{QStringLiteral("Ctrl+Shift+方向键")}, QStringLiteral("按方向切换窗格焦点")},
        {{QStringLiteral("Ctrl+Tab"), QStringLiteral("Ctrl+Shift+Tab"),
          QStringLiteral("Ctrl+PgDown"), QStringLiteral("Ctrl+PgUp")},
         QStringLiteral("切换到下一个 / 上一个标签页")},
        {{QStringLiteral("Ctrl+,")}, QStringLiteral("打开设置")},
        {{QStringLiteral("Ctrl+Shift+="), QStringLiteral("Ctrl+Shift+-"), QStringLiteral("Ctrl+Shift+0")},
         QStringLiteral("放大 / 缩小 / 重置终端字体")},
        {{QStringLiteral("Ctrl+Shift+C"), QStringLiteral("Ctrl+Shift+V")},
         QStringLiteral("复制 / 粘贴（也可用 Shift+Insert 粘贴）")},
    };
#endif
    int row = 0;
    for (const auto &item : shortcuts) {
        auto *keysWidget = new QWidget(shortcutCard);
        auto *keysLayout = new QHBoxLayout(keysWidget);
        keysLayout->setContentsMargins(0, 0, 0, 0);
        keysLayout->setSpacing(6);
        for (const QString &key : item.keys) {
            auto *keyLabel = new QLabel(key, keysWidget);
            keyLabel->setProperty("role", "keycap");
            keysLayout->addWidget(keyLabel);
        }
        keysLayout->addStretch(1);
        grid->addWidget(keysWidget, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
        auto *desc = new QLabel(item.description, shortcutCard);
        desc->setWordWrap(true);
        grid->addWidget(desc, row, 1);
        ++row;
    }
    layout->addWidget(shortcutCard);
    layout->addWidget(sectionLabel(QStringLiteral("关于 zerminal"), page));
    QFrame *aboutCard = makeCard(page);
    auto *aboutLayout = new QVBoxLayout(aboutCard);
    aboutLayout->setContentsMargins(16, 14, 16, 14);
    aboutLayout->setSpacing(8);
    auto *name = new QLabel(QStringLiteral("zerminal %1").arg(QStringLiteral(ZERMINAL_VERSION_STRING)),
                            aboutCard);
    name->setFont(uiFont(16, QFont::DemiBold));
    aboutLayout->addWidget(name);
    auto *description = new QLabel(
        QStringLiteral("Qt 5 / Qt 6 + C++17 现代终端：自定义 VT 终端渲染、Tabby 风格 JetBrains Mono 字体、"
                       "Kerminal 式嵌套分屏、OpenSSH 与内置 libssh2 双 SSH 后端、"
                       "主密码 AES-256-GCM 保险库以及会话布局恢复。"),
        aboutCard);
    description->setWordWrap(true);
    aboutLayout->addWidget(description);
    auto *configPath = new QLabel(
        QStringLiteral("配置文件：%1\n密码保险库：%2")
            .arg(ConfigStore::configFilePath(configDir_), CredentialVault::vaultFilePath(configDir_)),
        aboutCard);
    configPath->setProperty("role", "hint");
    configPath->setWordWrap(true);
    configPath->setTextInteractionFlags(Qt::TextSelectableByMouse);
    aboutLayout->addWidget(configPath);
    auto *license = new QLabel(
        QStringLiteral("本程序内置 JetBrains Mono 字体，依据 SIL Open Font License 1.1 分发。"),
        aboutCard);
    license->setProperty("role", "hint");
    license->setWordWrap(true);
    aboutLayout->addWidget(license);
    layout->addWidget(aboutCard);
    layout->addStretch(1);
    return page;
}

void SettingsDialog::clearLayout(QVBoxLayout *layout)
{
    if (!layout)
        return;
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (QWidget *widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
}

QWidget *SettingsDialog::makeHostRow(int index)
{
    if (index < 0 || index >= data_.profiles.size())
        return nullptr;
    const SshProfile &profile = data_.profiles.at(index);
    auto *row = new QFrame(hostsContainer_);
    row->setProperty("role", "rowCard");
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(14, 10, 8, 10);
    layout->setSpacing(8);
    auto *textLayout = new QVBoxLayout;
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(2);
    auto *name = new QLabel(profile.name, row);
    name->setFont(uiFont(13, QFont::DemiBold));
    name->setWordWrap(true);
    QString address = profile.user.isEmpty() ? profile.host
                                             : profile.user + QLatin1Char('@') + profile.host;
    if (profile.port != 22)
        address += QLatin1Char(':') + QString::number(profile.port);
    auto *subtitle = new QLabel(
        QStringLiteral("%1  ·  %2").arg(
            ConfigStore::normalizedSshBackend(profile.backend) == QLatin1String("builtin")
                ? QStringLiteral("内置 SSH") : QStringLiteral("OpenSSH"),
            address),
        row);
    subtitle->setProperty("role", "hint");
    subtitle->setWordWrap(true);
    textLayout->addWidget(name);
    textLayout->addWidget(subtitle);
    layout->addLayout(textLayout, 1);

    if (!profile.group.trimmed().isEmpty()) {
        QLabel *chip = chipLabel(QStringLiteral("分组 · %1").arg(profile.group.trimmed()), row);
        layout->addWidget(chip, 0, Qt::AlignVCenter);
    }
    if (!profile.jumpHostIds.isEmpty()) {
        QLabel *chip = chipLabel(QStringLiteral("跳板 ×%1").arg(profile.jumpHostIds.size()), row);
        layout->addWidget(chip, 0, Qt::AlignVCenter);
    }
    auto *edit = new IconButton(IconType::Edit, IconButton::Variant::Normal, QSize(28, 28), row);
    edit->setToolTip(QStringLiteral("编辑 SSH 主机"));
    edit->setAccessibleName(QStringLiteral("编辑"));
    connect(edit, &QAbstractButton::clicked, this, [this, index]() { editProfile(index); });
    layout->addWidget(edit, 0, Qt::AlignVCenter);
    auto *remove = new IconButton(IconType::Trash, IconButton::Variant::Danger, QSize(28, 28), row);
    remove->setToolTip(QStringLiteral("删除 SSH 主机"));
    remove->setAccessibleName(QStringLiteral("删除"));
    connect(remove, &QAbstractButton::clicked, this, [this, index]() { deleteProfile(index); });
    layout->addWidget(remove, 0, Qt::AlignVCenter);
    return row;
}

QWidget *SettingsDialog::makeJumpRow(int index)
{
    if (index < 0 || index >= data_.jumpHosts.size())
        return nullptr;
    const JumpHost &jump = data_.jumpHosts.at(index);
    auto *row = new QFrame(jumpsContainer_);
    row->setProperty("role", "rowCard");
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(14, 10, 8, 10);
    layout->setSpacing(8);
    auto *textLayout = new QVBoxLayout;
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(2);
    auto *name = new QLabel(jump.name, row);
    name->setFont(uiFont(13, QFont::DemiBold));
    name->setWordWrap(true);
    QString address = jump.user.isEmpty() ? jump.host
                                          : jump.user + QLatin1Char('@') + jump.host;
    if (jump.port != 22)
        address += QLatin1Char(':') + QString::number(jump.port);
    auto *subtitle = new QLabel(address, row);
    subtitle->setProperty("role", "hint");
    subtitle->setWordWrap(true);
    textLayout->addWidget(name);
    textLayout->addWidget(subtitle);
    layout->addLayout(textLayout, 1);

    int usedBy = 0;
    for (const SshProfile &profile : data_.profiles) {
        if (profile.jumpHostIds.contains(jump.id))
            ++usedBy;
    }
    layout->addWidget(chipLabel(authDisplayName(jump.authMethod), row), 0, Qt::AlignVCenter);
    if (usedBy > 0)
        layout->addWidget(chipLabel(QStringLiteral("用于 %1 台主机").arg(usedBy), row), 0,
                          Qt::AlignVCenter);
    auto *edit = new IconButton(IconType::Edit, IconButton::Variant::Normal, QSize(28, 28), row);
    edit->setToolTip(QStringLiteral("编辑跳板机"));
    edit->setAccessibleName(QStringLiteral("编辑"));
    connect(edit, &QAbstractButton::clicked, this, [this, index]() { editJumpHost(index); });
    layout->addWidget(edit, 0, Qt::AlignVCenter);
    auto *remove = new IconButton(IconType::Trash, IconButton::Variant::Danger, QSize(28, 28), row);
    remove->setToolTip(QStringLiteral("删除跳板机"));
    remove->setAccessibleName(QStringLiteral("删除"));
    connect(remove, &QAbstractButton::clicked, this, [this, index]() { deleteJumpHost(index); });
    layout->addWidget(remove, 0, Qt::AlignVCenter);
    return row;
}

void SettingsDialog::rebuildHosts()
{
    if (!hostsLayout_)
        return;
    clearLayout(hostsLayout_);
    if (data_.profiles.isEmpty()) {
        hostsLayout_->addWidget(hintLabel(
            QStringLiteral("尚未配置 SSH 主机。点击上方“新建 SSH 主机”创建第一个连接。"),
            hostsContainer_));
        return;
    }
    for (int i = 0; i < data_.profiles.size(); ++i) {
        if (QWidget *row = makeHostRow(i))
            hostsLayout_->addWidget(row);
    }
}

void SettingsDialog::rebuildJumps()
{
    if (!jumpsLayout_)
        return;
    clearLayout(jumpsLayout_);
    if (data_.jumpHosts.isEmpty()) {
        jumpsLayout_->addWidget(hintLabel(
            QStringLiteral("尚未配置跳板机。点击上方“新建跳板机”添加堡垒机，然后在 SSH 主机中按顺序选择。"),
            jumpsContainer_));
        return;
    }
    for (int i = 0; i < data_.jumpHosts.size(); ++i) {
        if (QWidget *row = makeJumpRow(i))
            jumpsLayout_->addWidget(row);
    }
}

QString SettingsDialog::vaultEntryLabel(const QString &key) const
{
    QString prefix;
    QString id;
    QString kind;
    if (key.startsWith(QLatin1String("profile:"))) {
        prefix = QStringLiteral("profile:");
    } else if (key.startsWith(QLatin1String("jump:"))) {
        prefix = QStringLiteral("jump:");
    }
    if (!prefix.isEmpty()) {
        QString rest = key.mid(prefix.size());
        if (rest.endsWith(QLatin1String(":password"))) {
            id = rest.left(rest.size() - 9);
            kind = QStringLiteral("密码");
        } else if (rest.endsWith(QLatin1String(":passphrase"))) {
            id = rest.left(rest.size() - 11);
            kind = QStringLiteral("密钥口令");
        }
    }
    if (prefix == QLatin1String("profile:")) {
        for (const SshProfile &profile : data_.profiles) {
            if (profile.id == id) {
                return QStringLiteral("SSH 主机 · %1 · %2").arg(profile.name, kind);
            }
        }
        return QStringLiteral("SSH 主机 · （已删除的主机）· %1").arg(kind);
    }
    if (prefix == QLatin1String("jump:")) {
        for (const JumpHost &jump : data_.jumpHosts) {
            if (jump.id == id)
                return QStringLiteral("跳板机 · %1 · %2").arg(jump.name, kind);
        }
        return QStringLiteral("跳板机 · （已删除的跳板机）· %1").arg(kind);
    }
    return key;
}

void SettingsDialog::rebuildVault()
{
    if (!vaultLayout_)
        return;
    clearLayout(vaultLayout_);
    if (!vault_)
        return;

    const bool exists = vault_->exists();
    const bool unlocked = vault_->isUnlocked();

    QFrame *statusCard = makeCard(vaultContainer_);
    auto *layout = new QVBoxLayout(statusCard);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(8);
    auto *title = new QLabel(
        !exists ? QStringLiteral("尚未创建密码保险库")
                : (unlocked ? QStringLiteral("保险库已解锁") : QStringLiteral("保险库已锁定")),
        statusCard);
    title->setFont(uiFont(16, QFont::DemiBold));
    layout->addWidget(title);
    auto *description = new QLabel(
        !exists ? QStringLiteral("创建主密码后，可在内置 SSH 的密码输入提示中勾选“保存到密码保险库”。"
                                 "保险库文件位于本机，使用 PBKDF2 + AES-256-GCM 加密。")
                : (unlocked ? QStringLiteral("解锁期间可管理已保存的凭据。锁定后，下次连接需要重新输入主密码。"
                                             "保险库文件已加密，不会在界面上显示明文。")
                            : QStringLiteral("输入主密码解锁后，才能在内置 SSH 连接中自动使用已保存的凭据。")),
        statusCard);
    description->setWordWrap(true);
    layout->addWidget(description);
    auto *fileLabel = new QLabel(QStringLiteral("保险库文件：%1").arg(vault_->filePath()), statusCard);
    fileLabel->setProperty("role", "hint");
    fileLabel->setWordWrap(true);
    fileLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(fileLabel);

    auto *buttons = new QWidget(statusCard);
    auto *buttonsLayout = new QHBoxLayout(buttons);
    buttonsLayout->setContentsMargins(0, 4, 0, 0);
    buttonsLayout->setSpacing(8);
    buttonsLayout->addStretch(1);
    if (!exists) {
        auto *create = new QPushButton(QStringLiteral("创建保险库"), buttons);
        create->setProperty("role", "primarySmall");
        create->setAutoDefault(false);
        connect(create, &QPushButton::clicked, this, [this]() {
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Create, vault_, this);
            if (dialog.exec() == QDialog::Accepted)
                rebuildVault();
        });
        buttonsLayout->addWidget(create);
    } else if (!unlocked) {
        auto *unlock = new QPushButton(QStringLiteral("解锁"), buttons);
        unlock->setProperty("role", "primarySmall");
        unlock->setAutoDefault(false);
        connect(unlock, &QPushButton::clicked, this, [this]() {
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Unlock, vault_, this);
            if (dialog.exec() == QDialog::Accepted)
                rebuildVault();
        });
        buttonsLayout->addWidget(unlock);
    } else {
        auto *change = new QPushButton(QStringLiteral("修改主密码"), buttons);
        change->setProperty("role", "small");
        change->setAutoDefault(false);
        connect(change, &QPushButton::clicked, this, [this]() {
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Change, vault_, this);
            if (dialog.exec() == QDialog::Accepted)
                rebuildVault();
        });
        buttonsLayout->addWidget(change);
        auto *lock = new QPushButton(QStringLiteral("立即锁定"), buttons);
        lock->setProperty("role", "small");
        lock->setAutoDefault(false);
        connect(lock, &QPushButton::clicked, this, [this]() {
            vault_->lock();
            rebuildVault();
        });
        buttonsLayout->addWidget(lock);
    }
    layout->addWidget(buttons);
    vaultLayout_->addWidget(statusCard);

    if (exists && unlocked) {
        vaultLayout_->addWidget(sectionLabel(QStringLiteral("已保存的凭据"), vaultContainer_));
        QStringList keys = vault_->keys();
        keys.sort(Qt::CaseInsensitive);
        if (keys.isEmpty()) {
            vaultLayout_->addWidget(hintLabel(
                QStringLiteral("保险库为空。连接内置 SSH 主机或跳板机时，在凭据提示中勾选“保存到密码保险库”即可添加。"),
                vaultContainer_));
        } else {
            vaultLayout_->addWidget(hintLabel(
                QStringLiteral("以下仅显示凭据条目，不显示密码或口令明文。"), vaultContainer_));
            for (const QString &key : keys) {
                auto *row = new QFrame(vaultContainer_);
                row->setProperty("role", "rowCard");
                auto *rowLayout = new QHBoxLayout(row);
                rowLayout->setContentsMargins(14, 8, 8, 8);
                rowLayout->setSpacing(8);
                auto *label = new QLabel(vaultEntryLabel(key), row);
                label->setWordWrap(true);
                rowLayout->addWidget(label, 1);
                auto *remove = new IconButton(IconType::Trash, IconButton::Variant::Danger,
                                              QSize(28, 28), row);
                remove->setToolTip(QStringLiteral("删除此凭据"));
                remove->setAccessibleName(QStringLiteral("删除凭据"));
                connect(remove, &QAbstractButton::clicked, this, [this, key]() {
                    if (!confirm(this, QStringLiteral("删除已保存的凭据"),
                                 QStringLiteral("确定从密码保险库中删除“%1”吗？").arg(vaultEntryLabel(key)),
                                 QStringLiteral("删除"))) {
                        return;
                    }
                    QString error;
                    if (!vault_->removeSecret(key, &error) && !error.isEmpty()) {
                        QMessageBox::warning(this, QStringLiteral("删除失败"), error);
                    }
                    rebuildVault();
                });
                rowLayout->addWidget(remove, 0, Qt::AlignVCenter);
                vaultLayout_->addWidget(row);
            }
        }
    } else if (exists) {
        vaultLayout_->addWidget(hintLabel(
            QStringLiteral("解锁后可查看和管理已保存的凭据条目（不会显示明文）。"), vaultContainer_));
    }
}

bool SettingsDialog::confirm(QWidget *parent, const QString &title, const QString &text,
                             const QString &acceptText)
{
    QMessageBox box(QMessageBox::Question, title, text, QMessageBox::NoButton, parent);
    box.setWindowTitle(title);
    box.setText(text);
    QPushButton *accept = box.addButton(acceptText, QMessageBox::AcceptRole);
    accept->setProperty("role", "primarySmall");
    QPushButton *cancel = box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    cancel->setProperty("role", "small");
    box.setDefaultButton(accept);
    box.exec();
    return box.clickedButton() == accept;
}

void SettingsDialog::addProfile()
{
    SshProfile fresh;
    ProfileEditorDialog dialog(fresh, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles), this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    data_.profiles.append(profile);
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::editProfile(int index)
{
    if (index < 0 || index >= data_.profiles.size())
        return;
    ProfileEditorDialog dialog(data_.profiles.at(index), data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles), this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    data_.profiles[index] = dialog.profile();
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::deleteProfile(int index)
{
    if (index < 0 || index >= data_.profiles.size())
        return;
    const SshProfile profile = data_.profiles.at(index);
    if (!confirm(this, QStringLiteral("删除 SSH 主机"),
                 QStringLiteral("确定删除 SSH 主机“%1”吗？已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。")
                     .arg(profile.name),
                 QStringLiteral("删除"))) {
        return;
    }
    data_.profiles.removeAt(index);
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::addJumpHost()
{
    JumpHost fresh;
    JumpHostEditorDialog dialog(fresh, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    JumpHost jump = dialog.jumpHost();
    if (jump.id.isEmpty())
        jump.id = ConfigStore::newId();
    data_.jumpHosts.append(jump);
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::editJumpHost(int index)
{
    if (index < 0 || index >= data_.jumpHosts.size())
        return;
    JumpHostEditorDialog dialog(data_.jumpHosts.at(index), this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    data_.jumpHosts[index] = dialog.jumpHost();
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::deleteJumpHost(int index)
{
    if (index < 0 || index >= data_.jumpHosts.size())
        return;
    const JumpHost jump = data_.jumpHosts.at(index);
    int usedBy = 0;
    for (const SshProfile &profile : data_.profiles) {
        if (profile.jumpHostIds.contains(jump.id))
            ++usedBy;
    }
    const QString text = usedBy > 0
        ? QStringLiteral("跳板机“%1”正被 %2 个 SSH 主机使用。删除后会同时从这些主机的跳板链中移除，是否继续？")
              .arg(jump.name).arg(usedBy)
        : QStringLiteral("确定删除跳板机“%1”吗？").arg(jump.name);
    if (!confirm(this, QStringLiteral("删除跳板机"), text, QStringLiteral("删除")))
        return;
    data_.jumpHosts.removeAt(index);
    for (SshProfile &profile : data_.profiles)
        profile.jumpHostIds.removeAll(jump.id);
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::updateFontPreview()
{
    if (!fontPreview_)
        return;
    fontPreview_->setAppearance(data_.appearance);
}

void SettingsDialog::save()
{
    ConfigStore::normalize(&data_);
    accept();
}

} // namespace zerminal
