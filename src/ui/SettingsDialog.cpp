#include "ui/SettingsDialog.h"

#include "core/QtCompat.h"
#include "ui/ShortcutUtils.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEnterEvent>
#endif

#include "Version.h"
#include "core/BoundedIo.h"
#include "core/ConfigStore.h"
#include "core/CredentialVault.h"
#include "core/ShortcutModel.h"
#include "core/SshConfigImport.h"
#include "core/SecureMemory.h"
#include "core/SshConnectionTester.h"
#include "core/SshTunnelManager.h"
#include "ui/Editors.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"
#include "ui_SettingsAppearancePage.h"
#include "ui_SettingsTerminalPage.h"

#include <QCheckBox>
#include <QCryptographicHash>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLockFile>
#include <QKeySequenceEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace zerminal {

namespace {

constexpr int kMaxVaultBackupBytes = 16 * 1024 * 1024;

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
    label->setTextFormat(Qt::PlainText);
    label->setToolTip(text);
    label->setText(QFontMetrics(uiFont(11, QFont::DemiBold)).elidedText(text, Qt::ElideMiddle, 128));
    label->setProperty("role", "chip");
    label->setAlignment(Qt::AlignCenter);
    label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return label;
}

QString authDisplayName(const QString &authMethod)
{
    const QString auth = ConfigStore::normalizedAuthMethod(authMethod);
    if (auth == QLatin1String("password"))
        return QStringLiteral("密码认证");
    if (auth == QLatin1String("keyboard-interactive"))
        return QStringLiteral("键盘交互 / OTP");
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
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(92);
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

        const QRectF swatch(1, 1, width() - 2, 62);
        const QColor outline = isChecked() || hasFocus() ? ui.accent
            : (hovered_ ? ui.textSecondary : ui.borderStrong);
        painter.setPen(QPen(outline, isChecked() ? 2.0 : 1.0));
        painter.setBrush(p.terminalBg);
        painter.drawRoundedRect(swatch, 8, 8);

        QFont mono(QStringLiteral("JetBrains Mono"));
        mono.setPixelSize(14);
        mono.setWeight(QFont::DemiBold);
        painter.setFont(mono);
        painter.setPen(p.terminalFg);
        painter.drawText(QPointF(12, 25), QStringLiteral(">_"));
        if (isChecked())
            paintIcon(painter, QRectF(width() - 27, 9, 18, 18), IconType::Check, p.accent, 2.6);

        painter.setPen(Qt::NoPen);
        const qreal step = qMin<qreal>((width() - 34) / 4.0, 15);
        for (int i = 0; i < 5; ++i) {
            painter.setBrush(p.terminalPalette[i + 1]);
            painter.drawEllipse(QPointF(17 + step * i, 45), 4.7, 4.7);
        }
        const QFont font = uiFont(12, isChecked() ? QFont::DemiBold : QFont::Normal);
        painter.setFont(font);
        painter.setPen(isChecked() ? ui.accent : ui.textSecondary);
        painter.drawText(QRect(0, 66, width(), 24), Qt::AlignCenter,
                         QFontMetrics(font).elidedText(p.name, Qt::ElideRight, width()));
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
        blink_.setInterval(530);
        connect(&blink_, &QTimer::timeout, this, [this]() {
            cursorVisible_ = !cursorVisible_;
            update();
        });
    }

    void setAppearance(const AppearanceSettings &appearance)
    {
        appearance_ = appearance;
        cursorVisible_ = true;
        if (appearance.cursorBlink)
            blink_.start();
        else
            blink_.stop();
        QFont font(appearance_.fontFamily);
        font.setPixelSize(qBound(8, appearance_.fontSize, 48));
        const QFontMetricsF fm(font);
        const qreal lineHeight = qMax<qreal>(fm.height(), std::ceil(fm.height() * qBound(1.0, appearance_.lineHeight, 2.0)));
        const int wanted = static_cast<int>(lineHeight * 3.0 + 28.0);
        setFixedHeight(qMax(118, wanted));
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
        const qreal left = 18.0;
        const qreal baseline = (height() - 3 * lineHeight) / 2 + fm.ascent() + (lineHeight - fm.height()) / 2.0;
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
            {QStringLiteral("dev@Zerminal"), t.terminalPalette[2]},
            {QStringLiteral(" ~/workspace "), t.terminalPalette[4]},
            {QStringLiteral("main"), t.terminalPalette[5]},
        }, bold, static_cast<int>(rightLimit));
        drawSegments(baseline + lineHeight, {
            {QStringLiteral("$ "), t.terminalPalette[2]},
            {QStringLiteral("echo "), fg},
            {QStringLiteral("\"你好，世界\""), t.terminalPalette[3]},
        }, font, static_cast<int>(rightLimit));
        drawSegments(baseline + lineHeight * 2.0, {
            {QStringLiteral("你好，世界"), fg},
        }, font, static_cast<int>(rightLimit));
        if (cursorVisible_) {
            const qreal x = left + fm.horizontalAdvance(QStringLiteral("你好，世界 "));
            const qreal y = baseline + lineHeight * 2 - fm.ascent();
            const qreal w = fm.horizontalAdvance(QLatin1Char('M'));
            const qreal h = fm.height();
            QRectF cursor(x, y, w, h);
            if (appearance_.cursorStyle == CursorStyle::Bar)
                cursor.setWidth(2);
            if (appearance_.cursorStyle == CursorStyle::Underline)
                cursor.setTop(y + h - 2);
            painter.fillRect(cursor, t.terminalCursor);
        }
        painter.restore();
        painter.setPen(QPen(t.border, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    }

private:
    QTimer blink_;
    bool cursorVisible_ = true;
    AppearanceSettings appearance_;
};

SettingsDialog::SettingsDialog(const AppConfigData &config, CredentialVault *vault,
                               const QString &configDir, QWidget *parent, const QString &initialPage,
                               SshPromptHandler promptHandler, SshTunnelManager *tunnelManager)
    : ZDialog(QStringLiteral("设置"), parent)
    , data_(config)
    , vault_(vault)
    , configDir_(configDir)
    , promptHandler_(std::move(promptHandler))
    , tunnelManager_(tunnelManager)
{
    if (vault_) {
        const QString path = vault_->filePath();
        const QFileInfo info(path);
        vaultFileExisted_ = info.exists() || info.isSymLink();
        if (!vaultFileExisted_) {
            vaultBackupCaptured_ = true;
            vaultDiskStateKnown_ = true;
            vaultExpectedExists_ = false;
        } else {
            QString readError;
            QByteArray raw;
            if (readRegularFileBounded(path, kMaxVaultBackupBytes, &raw, &readError)) {
                vaultFileBackup_ = raw;
                vaultBackupCaptured_ = true;
                vaultDiskHash_ = QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
                vaultDiskStateKnown_ = true;
                vaultExpectedExists_ = true;
            } else {
                vaultSnapshotError_ = readError;
                vaultExpectedExists_ = true;
            }
            cleanseByteArray(&raw);
        }
    }
    setMinimumSize(864, 540);
    resize(990, 680);
    bodyLayout()->setContentsMargins(0, 0, 0, 0);
    bodyLayout()->setSpacing(0);

    connectionTester_ = new SshConnectionTester(this);
    connect(connectionTester_, &SshConnectionTester::finished, this,
            [this](bool success, bool needsInteraction, const QString &message) {
                for (QPushButton *button :
                     findChildren<QPushButton *>(QStringLiteral("connectionTestButton"))) {
                    button->setEnabled(true);
                    if (button->text() == QStringLiteral("测试中…"))
                        button->setText(QStringLiteral("测试"));
                }
                if (success)
                    ZDialog::information(this, QStringLiteral("连接成功"), message);
                else if (needsInteraction)
                    ZDialog::information(this, QStringLiteral("需要交互认证"), message);
                else
                    ZDialog::warning(this, QStringLiteral("连接失败"), message);
            });

    auto *nav = new QWidget(this);
    nav->setObjectName(QStringLiteral("settingsNav"));
    nav->setFixedWidth(184);
    auto *navLayout = new QVBoxLayout(nav);
    navLayout->setContentsMargins(12, 20, 12, 18);
    navLayout->setSpacing(4);

    pages_ = new QStackedWidget(this);
    pages_->setStyleSheet(QStringLiteral("QStackedWidget { background: transparent; }"));

    QWidget *appearanceContent = buildAppearancePage();
    QWidget *terminalContent = buildTerminalPage();
    QWidget *sftpContent = buildSftpPage();
    QWidget *hostsContent = buildHostsPage();
    QWidget *jumpsContent = buildJumpsPage();
    QWidget *vaultContent = buildVaultPage();
    QWidget *shortcutsContent = buildShortcutsPage();
    QWidget *aboutContent = buildAboutPage();

    const QVector<QPair<QString, QScrollArea *>> builtPages = {
        {QStringLiteral("appearance"), wrapPage(appearanceContent)},
        {QStringLiteral("terminal"), wrapPage(terminalContent)},
        {QStringLiteral("sftp"), wrapPage(sftpContent)},
        {QStringLiteral("hosts"), wrapPage(hostsContent)},
        {QStringLiteral("jumps"), wrapPage(jumpsContent)},
        {QStringLiteral("vault"), wrapPage(vaultContent)},
        {QStringLiteral("shortcuts"), wrapPage(shortcutsContent)},
        {QStringLiteral("about"), wrapPage(aboutContent)},
    };
    for (const auto &entry : builtPages) {
        pageIds_.append(entry.first);
        pages_->addWidget(entry.second);
    }

    const QVector<QPair<QString, IconType>> navItems = {
        {QStringLiteral("外观"), IconType::Palette},
        {QStringLiteral("终端与启动"), IconType::Terminal},
        {QStringLiteral("SFTP"), IconType::FolderOpen},
        {QStringLiteral("SSH 主机"), IconType::Server},
        {QStringLiteral("跳板机"), IconType::Shield},
        {QStringLiteral("密码保险库"), IconType::Vault},
        {QStringLiteral("快捷键"), IconType::Keyboard},
        {QStringLiteral("关于"), IconType::Info},
    };
    for (int i = 0; i < navItems.size(); ++i) {
        QPushButton *button = makeNavButton(navItems.at(i).first, navItems.at(i).second, i);
        button->setMinimumHeight(40);
        navLayout->addWidget(button);
        navButtons_.append(button);
    }
    navLayout->addStretch(1);

    auto *bodyRow = new QWidget(this);
    auto *bodyRowLayout = new QHBoxLayout(bodyRow);
    bodyRowLayout->setContentsMargins(0, 0, 0, 0);
    bodyRowLayout->setSpacing(0);
    bodyRowLayout->addWidget(nav);
    bodyRowLayout->addWidget(pages_, 1);
    bodyLayout()->addWidget(bodyRow);

    footerLayout()->setContentsMargins(24, 14, 24, 14);
    auto *version = hintLabel(QStringLiteral("Zerminal  %1").arg(QStringLiteral(ZERMINAL_VERSION_STRING)), this);
    version->setContentsMargins(12, 0, 12, 0);
    footerLayout()->addWidget(version);
    footerLayout()->addStretch(1);
    auto *cancel = new QPushButton(QStringLiteral("取消"), this);
    cancel->setProperty("role", "ghost");
    cancel->setAutoDefault(false);
    auto *saveButton = new QPushButton(QStringLiteral("保存并应用"), this);
    saveButton->setProperty("role", "primary");
    saveButton->setDefault(true);
    footerLayout()->addWidget(cancel);
    footerLayout()->addWidget(saveButton);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(saveButton, &QPushButton::clicked, this, &SettingsDialog::save);

    rebuildHosts();
    rebuildJumps();
    rebuildVault();
    rebuildShortcuts();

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
    auto *button = new QPushButton(QStringLiteral("  ") + text, this);
    button->setAccessibleName(text);
    button->setProperty("role", "nav");
    button->setCheckable(true);
    button->setAutoExclusive(true);
    button->setAutoDefault(false);
    QIcon symbol = makeIcon(icon, theme().textSecondary, 18);
    symbol.addPixmap(makeIcon(icon, theme().accent, 18).pixmap(36), QIcon::Normal, QIcon::On);
    button->setIcon(symbol);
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
    if (!subtitle.isEmpty())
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
    themeGrid->setHorizontalSpacing(10);
    themeCards_.clear();
    const QVector<Theme> &themes = ThemeManager::instance().themes();
    for (int i = 0; i < themes.size(); ++i) {
        auto *card = new ThemeCard(themes.at(i), ui.themeCardsHost);
        themeCards_.append(card);
        themeGrid->setColumnStretch(i, 1);
        themeGrid->addWidget(card, 0, i);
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
    ui.fontFamilyCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    ui.fontGrid->setColumnMinimumWidth(0, 72);
    ui.fontGrid->setColumnMinimumWidth(2, 60);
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
                updateFontPreview();
            });
    connect(ui.cursorBlinkCheck, &QCheckBox::toggled, this, [this](bool checked) {
        data_.appearance.cursorBlink = checked;
        updateFontPreview();
    });
    return page;
}

QWidget *SettingsDialog::buildTerminalPage()
{
    auto *page = new QWidget(this);
    Ui::SettingsTerminalPage ui;
    ui.setupUi(page);
    ui.sshGrid->setColumnStretch(2, 1);

    ui.shellEdit->setText(data_.terminal.shell);
    ui.workingDirectoryEdit->setText(data_.terminal.workingDirectory);
    ui.scrollbackSpin->setValue(data_.terminal.scrollbackLines);
    ui.copyOnSelectCheck->setChecked(data_.terminal.copyOnSelect);
    ui.rightClickPasteCheck->setChecked(data_.terminal.rightClickPaste);
    ui.restoreSessionCheck->setChecked(data_.session.restoreOnStartup);
    ui.autoReconnectCheck->setChecked(data_.session.autoReconnectSsh);
    ui.autoReconnectCheck->setEnabled(data_.session.restoreOnStartup);
    ui.autoReconnectOnDisconnectCheck->setChecked(data_.session.autoReconnectOnDisconnect);
    ui.reconnectAttemptsSpin->setValue(data_.session.reconnectAttempts);
    ui.reconnectIntervalSpin->setValue(data_.session.reconnectInterval);
    ui.reconnectAttemptsSpin->setEnabled(data_.session.autoReconnectOnDisconnect);
    ui.reconnectIntervalSpin->setEnabled(data_.session.autoReconnectOnDisconnect);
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
    connect(ui.rightClickPasteCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.terminal.rightClickPaste = checked; });
    QCheckBox *autoReconnectCheck = ui.autoReconnectCheck;
    connect(ui.restoreSessionCheck, &QCheckBox::toggled, this,
            [this, autoReconnectCheck](bool checked) {
                data_.session.restoreOnStartup = checked;
                autoReconnectCheck->setEnabled(checked);
            });
    connect(ui.autoReconnectCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.session.autoReconnectSsh = checked; });
    QSpinBox *reconnectAttemptsSpin = ui.reconnectAttemptsSpin;
    QSpinBox *reconnectIntervalSpin = ui.reconnectIntervalSpin;
    connect(ui.autoReconnectOnDisconnectCheck, &QCheckBox::toggled, this,
            [this, reconnectAttemptsSpin, reconnectIntervalSpin](bool checked) {
                data_.session.autoReconnectOnDisconnect = checked;
                reconnectAttemptsSpin->setEnabled(checked);
                reconnectIntervalSpin->setEnabled(checked);
            });
    connect(ui.reconnectAttemptsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.session.reconnectAttempts = value; });
    connect(ui.reconnectIntervalSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.session.reconnectInterval = value; });
    connect(ui.connectTimeoutSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.ssh.connectTimeout = value; });
    connect(ui.keepAliveCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.ssh.keepAlive = checked; });
    return page;
}

QWidget *SettingsDialog::buildSftpPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("SFTP"),
                             QStringLiteral("配置 SFTP 列表默认排序、高级搜索预算和常用目录书签。"),
                             &layout);
    QFrame *card = makeCard(page);
    auto *grid = new QGridLayout(card);
    grid->setContentsMargins(16, 14, 16, 14);
    grid->setHorizontalSpacing(16);
    grid->setVerticalSpacing(10);
    grid->setColumnStretch(1, 1);

    auto *sortLabel = new QLabel(QStringLiteral("列表排序"), card);
    auto *sortCombo = new QComboBox(card);
    sortCombo->setObjectName(QStringLiteral("sftpSortFieldCombo"));
    sortCombo->addItem(QStringLiteral("名称"), QStringLiteral("name"));
    sortCombo->addItem(QStringLiteral("大小"), QStringLiteral("size"));
    sortCombo->addItem(QStringLiteral("修改时间"), QStringLiteral("modified"));
    sortCombo->setCurrentIndex(
        qMax(0, sortCombo->findData(data_.sftp.sortField)));
    connect(sortCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, sortCombo](int) {
                data_.sftp.sortField = sortCombo->currentData().toString();
            });
    grid->addWidget(sortLabel, 0, 0);
    grid->addWidget(sortCombo, 0, 1);

    auto *ascending = new QCheckBox(QStringLiteral("按升序排列"), card);
    ascending->setObjectName(QStringLiteral("sftpSortAscendingCheck"));
    ascending->setChecked(data_.sftp.sortAscending);
    connect(ascending, &QCheckBox::toggled, this,
            [this](bool checked) { data_.sftp.sortAscending = checked; });
    grid->addWidget(ascending, 1, 1);

    auto *directoriesFirst = new QCheckBox(QStringLiteral("目录优先"), card);
    directoriesFirst->setObjectName(QStringLiteral("sftpDirectoriesFirstCheck"));
    directoriesFirst->setChecked(data_.sftp.directoriesFirst);
    connect(directoriesFirst, &QCheckBox::toggled, this,
            [this](bool checked) { data_.sftp.directoriesFirst = checked; });
    grid->addWidget(directoriesFirst, 2, 1);

    auto *searchHint = hintLabel(
        QStringLiteral("高级搜索在达到任一上限后停止，并提示结果可能不完整。"), card);
    searchHint->setWordWrap(true);
    grid->addWidget(searchHint, 3, 0, 1, 2);

    auto *maxDirectoriesLabel = new QLabel(QStringLiteral("最多扫描目录"), card);
    auto *maxDirectories = new QSpinBox(card);
    maxDirectories->setObjectName(QStringLiteral("sftpSearchMaxDirectoriesSpin"));
    maxDirectories->setRange(1, kSftpSearchDirectoriesLimit);
    maxDirectories->setValue(data_.sftp.searchMaxDirectories);
    maxDirectories->setSuffix(QStringLiteral(" 个"));
    connect(maxDirectories, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.sftp.searchMaxDirectories = value; });
    grid->addWidget(maxDirectoriesLabel, 4, 0);
    grid->addWidget(maxDirectories, 4, 1);

    auto *maxEntriesLabel = new QLabel(QStringLiteral("最多检查条目"), card);
    auto *maxEntries = new QSpinBox(card);
    maxEntries->setObjectName(QStringLiteral("sftpSearchMaxEntriesSpin"));
    maxEntries->setRange(1, kSftpSearchEntriesLimit);
    maxEntries->setValue(data_.sftp.searchMaxEntries);
    maxEntries->setSuffix(QStringLiteral(" 个"));
    connect(maxEntries, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.sftp.searchMaxEntries = value; });
    grid->addWidget(maxEntriesLabel, 5, 0);
    grid->addWidget(maxEntries, 5, 1);

    auto *maxResultsLabel = new QLabel(QStringLiteral("最多返回结果"), card);
    auto *maxResults = new QSpinBox(card);
    maxResults->setObjectName(QStringLiteral("sftpSearchMaxResultsSpin"));
    maxResults->setRange(1, kSftpSearchResultsLimit);
    maxResults->setValue(data_.sftp.searchMaxResults);
    maxResults->setSuffix(QStringLiteral(" 条"));
    connect(maxResults, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.sftp.searchMaxResults = value; });
    grid->addWidget(maxResultsLabel, 6, 0);
    grid->addWidget(maxResults, 6, 1);

    auto *bookmarkHint = hintLabel(
        QStringLiteral("在 SFTP 侧栏的路径栏书签菜单中添加当前目录，这里可以移除已有书签。"), card);
    bookmarkHint->setWordWrap(true);
    grid->addWidget(bookmarkHint, 7, 0, 1, 2);

    auto *bookmarkList = new QListWidget(card);
    bookmarkList->setObjectName(QStringLiteral("sftpBookmarksList"));
    bookmarkList->setSelectionMode(QAbstractItemView::ExtendedSelection);
    bookmarkList->setMaximumHeight(120);
    for (const QString &path : data_.sftp.bookmarks) {
        auto *item = new QListWidgetItem(path, bookmarkList);
        item->setToolTip(path);
    }
    grid->addWidget(bookmarkList, 8, 0, 1, 2);

    auto *removeBookmarks = new QPushButton(QStringLiteral("移除所选书签"), card);
    removeBookmarks->setObjectName(QStringLiteral("sftpRemoveBookmarkButton"));
    removeBookmarks->setEnabled(false);
    connect(bookmarkList, &QListWidget::itemSelectionChanged, this,
            [bookmarkList, removeBookmarks]() {
                removeBookmarks->setEnabled(!bookmarkList->selectedItems().isEmpty());
            });
    connect(removeBookmarks, &QPushButton::clicked, this,
            [this, bookmarkList]() {
                const QList<QListWidgetItem *> selected = bookmarkList->selectedItems();
                for (QListWidgetItem *item : selected)
                    delete bookmarkList->takeItem(bookmarkList->row(item));
                QStringList bookmarks;
                for (int i = 0; i < bookmarkList->count(); ++i)
                    bookmarks.append(bookmarkList->item(i)->text());
                data_.sftp.bookmarks = bookmarks;
            });
    grid->addWidget(removeBookmarks, 9, 0, 1, 2, Qt::AlignLeft);

    layout->addWidget(card);
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::buildHostsPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("SSH 主机"),
                             QStringLiteral("管理连接方式、登录账号和跳板路径。"),
                             &layout);
    auto *actions = new QWidget(page);
    auto *actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->addStretch(1);
    auto *import = new QPushButton(QStringLiteral("从 SSH 配置导入…"), actions);
    import->setObjectName(QStringLiteral("importSshConfigButton"));
    import->setProperty("role", "small");
    import->setAutoDefault(false);
    actionsLayout->addWidget(import);
    connect(import, &QPushButton::clicked, this, &SettingsDialog::importProfiles);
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
                             QStringLiteral("可在多个 SSH 主机中复用跳板机，并按顺序连接。"),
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
                             QStringLiteral("用主密码保护本机保存的 SSH 密码和私钥口令。主密码不会被保存。"),
                             &layout);
    vaultContainer_ = new QWidget(page);
    vaultLayout_ = new QVBoxLayout(vaultContainer_);
    vaultLayout_->setContentsMargins(0, 0, 0, 0);
    vaultLayout_->setSpacing(10);
    layout->addWidget(vaultContainer_);
    layout->addStretch(1);
    return page;
}

void SettingsDialog::rebuildShortcuts()
{
    if (!shortcutsContainer_ || !shortcutsLayout_)
        return;
    clearLayout(shortcutsLayout_);
    for (const ShortcutSpec &spec : shortcutSpecs()) {
        QFrame *card = makeCard(shortcutsContainer_);
        auto *row = new QHBoxLayout(card);
        row->setContentsMargins(14, 10, 10, 10);
        row->setSpacing(10);
        auto *textLayout = new QVBoxLayout;
        textLayout->setContentsMargins(0, 0, 0, 0);
        textLayout->setSpacing(2);
        auto *title = new QLabel(spec.title, card);
        title->setFont(uiFont(13, QFont::DemiBold));
        textLayout->addWidget(title);
        if (!spec.description.isEmpty()) {
            auto *hint = new QLabel(spec.description, card);
            hint->setProperty("role", "hint");
            hint->setWordWrap(true);
            textLayout->addWidget(hint);
        }
        row->addLayout(textLayout, 1);
        auto *edit = new QKeySequenceEdit(card);
        edit->setObjectName(QStringLiteral("shortcut_%1").arg(spec.id));
        edit->setFixedWidth(210);
        edit->setKeySequence(QKeySequence(effectiveShortcutKeys(spec.id, data_.shortcuts.value(spec.id)).value(0)));
        connect(edit, &QKeySequenceEdit::keySequenceChanged, this,
                [this, id = spec.id](const QKeySequence &sequence) {
                    const QString portable = sequence.toString(QKeySequence::PortableText);
                    if (portable.isEmpty()) {
                        data_.shortcuts.remove(id);
                    } else {
                        ShortcutState state;
                        state.keys = QStringList{portable};
                        data_.shortcuts.insert(id, state);
                    }
                    updateShortcutConflictMarkers();
                });
        row->addWidget(edit, 0, Qt::AlignVCenter);
        auto *reset = new QPushButton(QStringLiteral("恢复默认"), card);
        reset->setProperty("role", "small");
        reset->setAutoDefault(false);
        connect(reset, &QPushButton::clicked, this, [this, id = spec.id]() { resetShortcut(id); });
        row->addWidget(reset, 0, Qt::AlignVCenter);
        shortcutsLayout_->addWidget(card);
    }
    shortcutsLayout_->addStretch(1);
    updateShortcutConflictMarkers();
}

void SettingsDialog::updateShortcutConflictMarkers()
{
    if (!shortcutsContainer_)
        return;
    const QVector<ShortcutSpec> specs = shortcutSpecs();
    const QList<QKeySequenceEdit *> edits = shortcutsContainer_->findChildren<QKeySequenceEdit *>();
    for (QKeySequenceEdit *edit : edits) {
        const QString objectName = edit->objectName();
        if (!objectName.startsWith(QStringLiteral("shortcut_")))
            continue;
        const QString id = objectName.mid(QStringLiteral("shortcut_").size());
        const QStringList keys = effectiveShortcutKeys(id, data_.shortcuts.value(id));
        bool conflict = false;
        QString conflictTitle;
        for (const ShortcutSpec &other : specs) {
            if (other.id == id)
                continue;
            if (shortcutKeysConflict(
                    keys, effectiveShortcutKeys(other.id, data_.shortcuts.value(other.id)))) {
                conflict = true;
                conflictTitle = other.title;
                break;
            }
        }
        edit->setToolTip(conflict ? QStringLiteral("与“%1”冲突").arg(conflictTitle)
                                  : QString());
        if (auto *line = edit->findChild<QLineEdit *>()) {
            if (line->property("shortcutConflict").toBool() != conflict) {
                line->setProperty("shortcutConflict", conflict);
                line->style()->unpolish(line);
                line->style()->polish(line);
            }
        }
    }
}

void SettingsDialog::resetShortcut(const QString &actionId)
{
    data_.shortcuts.remove(actionId);
    rebuildShortcuts();
}

QWidget *SettingsDialog::buildShortcutsPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("快捷键"),
                             QStringLiteral("点击快捷键输入框后按下新组合键；清空可恢复默认。Esc 取消当前输入。"),
                             &layout);
    shortcutsContainer_ = new QWidget(page);
    shortcutsLayout_ = new QVBoxLayout(shortcutsContainer_);
    shortcutsLayout_->setContentsMargins(0, 0, 0, 0);
    shortcutsLayout_->setSpacing(6);
    layout->addWidget(shortcutsContainer_);
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::buildAboutPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("关于"),
                             QStringLiteral("Zerminal 版本、配置文件与许可证信息。"),
                             &layout);
    QFrame *aboutCard = makeCard(page);
    auto *aboutLayout = new QVBoxLayout(aboutCard);
    aboutLayout->setContentsMargins(16, 14, 16, 14);
    aboutLayout->setSpacing(8);
    auto *name = new QLabel(QStringLiteral("Zerminal %1").arg(QStringLiteral(ZERMINAL_VERSION_STRING)),
                            aboutCard);
    name->setFont(uiFont(16, QFont::DemiBold));
    aboutLayout->addWidget(name);
    auto *description = new QLabel(
        QStringLiteral("支持本地终端、嵌套分屏、SSH 多级跳板与 SFTP 文件传输。"),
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
            widget->setParent(nullptr);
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
    layout->setSpacing(12);
    auto *icon = new QLabel(row);
    icon->setPixmap(makeIcon(IconType::Server, theme().textSecondary, 20).pixmap(20));
    layout->addWidget(icon);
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
        QLabel *chip = chipLabel(profile.group.trimmed(), row);
        layout->addWidget(chip, 0, Qt::AlignVCenter);
    }
    if (!profile.jumpHostIds.isEmpty()) {
        QLabel *chip = chipLabel(QStringLiteral("跳板 ×%1").arg(profile.jumpHostIds.size()), row);
        layout->addWidget(chip, 0, Qt::AlignVCenter);
    }
    auto *test = new QPushButton(QStringLiteral("测试"), row);
    test->setObjectName(QStringLiteral("connectionTestButton"));
    test->setProperty("role", "small");
    test->setAutoDefault(false);
    test->setMinimumWidth(58);
    test->setToolTip(QStringLiteral("测试 SSH 连接（包含跳板链）"));
    test->setAccessibleName(QStringLiteral("测试连接"));
    test->setEnabled(!connectionTester_ || !connectionTester_->isRunning());
    connect(test, &QPushButton::clicked, this,
            [this, index, test]() { startConnectionTest(test, index, false); });
    layout->addWidget(test, 0, Qt::AlignVCenter);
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
    layout->setSpacing(12);
    auto *icon = new QLabel(row);
    icon->setPixmap(makeIcon(IconType::Shield, theme().textSecondary, 20).pixmap(20));
    layout->addWidget(icon);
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
    auto *test = new QPushButton(QStringLiteral("测试"), row);
    test->setObjectName(QStringLiteral("connectionTestButton"));
    test->setProperty("role", "small");
    test->setAutoDefault(false);
    test->setMinimumWidth(58);
    test->setToolTip(QStringLiteral("测试跳板机连接"));
    test->setAccessibleName(QStringLiteral("测试连接"));
    test->setEnabled(!connectionTester_ || !connectionTester_->isRunning());
    connect(test, &QPushButton::clicked, this,
            [this, index, test]() { startConnectionTest(test, index, true); });
    layout->addWidget(test, 0, Qt::AlignVCenter);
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

void SettingsDialog::startConnectionTest(QPushButton *button, int index, bool jumpHost)
{
    if (!connectionTester_ || connectionTester_->isRunning() || !button)
        return;
    if (jumpHost) {
        if (index < 0 || index >= data_.jumpHosts.size())
            return;
    } else if (index < 0 || index >= data_.profiles.size()) {
        return;
    }

    for (QPushButton *candidate :
         findChildren<QPushButton *>(QStringLiteral("connectionTestButton"))) {
        candidate->setEnabled(false);
    }
    button->setText(QStringLiteral("测试中…"));

    if (jumpHost)
        connectionTester_->testJumpHost(data_.jumpHosts.at(index), data_, promptHandler_);
    else
        connectionTester_->testProfile(data_.profiles.at(index), data_, promptHandler_);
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
    } else if (key.startsWith(QLatin1String("tunnel:"))) {
        prefix = QStringLiteral("tunnel:");
    }
    if (!prefix.isEmpty()) {
        QString rest = key.mid(prefix.size());
        if (rest.endsWith(QLatin1String(":password"))) {
            id = rest.left(rest.size() - 9);
            kind = QStringLiteral("密码");
        } else if (rest.endsWith(QLatin1String(":passphrase"))) {
            id = rest.left(rest.size() - 11);
            kind = QStringLiteral("密钥口令");
        } else if (rest.endsWith(QLatin1String(":socks-password"))) {
            id = rest.left(rest.size() - 15);
            kind = QStringLiteral("SOCKS5 密码");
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
    if (prefix == QLatin1String("tunnel:")) {
        for (const SshTunnel &tunnel : data_.tunnels) {
            if (tunnel.id == id) {
                return QStringLiteral("隧道 · %1 · %2")
                    .arg(tunnel.name.isEmpty() ? tunnel.type : tunnel.name, kind);
            }
        }
        return QStringLiteral("隧道 · （已删除的隧道）· %1").arg(kind);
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
            QPointer<SettingsDialog> self(this);
            if (!self)
                return;
            QString baselineError;
            if (!self->prepareVaultMutation(&baselineError)) {
                ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"), baselineError);
                if (self)
                    self->rebuildVault();
                return;
            }
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Create, vault_);
            dialog.setCenterAnchor(this);
            if (dialog.exec() == QDialog::Accepted && self) {
                self->finishVaultMutation();
                self->rebuildVault();
            }
        });
        buttonsLayout->addWidget(create);
    } else if (!unlocked) {
        auto *unlock = new QPushButton(QStringLiteral("解锁"), buttons);
        unlock->setProperty("role", "primarySmall");
        unlock->setAutoDefault(false);
        connect(unlock, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Unlock, vault_);
            dialog.setCenterAnchor(this);
            if (dialog.exec() == QDialog::Accepted && self)
                self->rebuildVault();
        });
        buttonsLayout->addWidget(unlock);
    } else {
        auto *change = new QPushButton(QStringLiteral("修改主密码"), buttons);
        change->setProperty("role", "small");
        change->setAutoDefault(false);
        connect(change, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            if (!self)
                return;
            QString baselineError;
            if (!self->prepareVaultMutation(&baselineError)) {
                ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"), baselineError);
                if (self)
                    self->rebuildVault();
                return;
            }
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Change, vault_);
            dialog.setCenterAnchor(this);
            if (dialog.exec() == QDialog::Accepted && self) {
                self->finishVaultMutation();
                self->rebuildVault();
            }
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
                QStringLiteral("保险库为空。连接内置 SSH 主机或跳板机、或启动需要认证的 SOCKS5 隧道时，"
                               "在凭据提示中勾选“保存到密码保险库”即可添加。"),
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
                    QPointer<SettingsDialog> self(this);
                    if (!self)
                        return;
                    QString baselineError;
                    if (!self->prepareVaultMutation(&baselineError)) {
                        ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"),
                                         baselineError);
                        if (self)
                            self->rebuildVault();
                        return;
                    }
                    if (!confirm(this, QStringLiteral("删除已保存的凭据"),
                                 QStringLiteral("确定从密码保险库中删除“%1”吗？").arg(vaultEntryLabel(key)),
                                 QStringLiteral("删除"))
                        || !self) {
                        return;
                    }
                    if (!self->prepareVaultMutation(&baselineError)) {
                        ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"),
                                         baselineError);
                        if (self)
                            self->rebuildVault();
                        return;
                    }
                    QString error;
                    if (!self->vault_->removeSecret(key, &error)) {
                        if (!error.isEmpty())
                            ZDialog::warning(self.data(), QStringLiteral("删除失败"), error);
                        if (!self)
                            return;
                        self->rebuildVault();
                        return;
                    }
                    if (self) {
                        self->finishVaultMutation();
                        self->rebuildVault();
                    }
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

SettingsDialog::~SettingsDialog()
{
    rollbackVaultChanges();
}

bool SettingsDialog::confirm(QWidget *parent, const QString &title, const QString &text,
                             const QString &acceptText)
{
    return ZDialog::confirm(parent, title, text, acceptText);
}

bool SettingsDialog::prepareVaultMutation(QString *error)
{
    if (error)
        error->clear();
    if (!vault_)
        return false;
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (!vaultDiskStateKnown_) {
        return fail(QStringLiteral(
            "无法确认保险库当前状态（初始快照读取失败）。请关闭并重新打开设置后再试。"));
    }
    const QString path = vault_->filePath();
    const bool currentExists = QFileInfo::exists(path) || QFileInfo(path).isSymLink();
    if (!vaultExpectedExists_) {
        if (currentExists) {
            return fail(QStringLiteral(
                "保险库在设置期间已被创建或修改。为避免覆盖最新数据，请重新打开设置后再试。"));
        }
    } else {
        QByteArray raw;
        QString readError;
        bool readable = false;
        QByteArray currentHash;
        if (currentExists) {
            readable = readRegularFileBounded(path, kMaxVaultBackupBytes, &raw, &readError);
            if (readable) {
                currentHash =
                    QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
            }
        }
        cleanseByteArray(&raw);
        if (!currentExists || !readable || currentHash != vaultDiskHash_) {
            return fail(QStringLiteral(
                "保险库在设置期间被其他连接或进程修改。为避免覆盖最新数据，"
                "请重新打开设置后再试。"));
        }
    }
    vaultPendingRevision_ = vault_->writeRevision();
    return true;
}

void SettingsDialog::finishVaultMutation()
{
    if (!vault_)
        return;
    const quint64 revision = vault_->writeRevision();
    if (revision == vaultPendingRevision_)
        return;
    if (revision != vaultPendingRevision_ + 1) {
        vaultMutated_ = true;
        vaultDiskStateKnown_ = false;
        vaultDiskHash_.clear();
        return;
    }
    QByteArray raw;
    QString readError;
    if (readRegularFileBounded(vault_->filePath(), kMaxVaultBackupBytes, &raw, &readError)) {
        vaultDiskHash_ = QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
        vaultDiskStateKnown_ = true;
        vaultExpectedExists_ = true;
    } else {
        vaultDiskStateKnown_ = false;
        vaultDiskHash_.clear();
    }
    vaultMutated_ = true;
    cleanseByteArray(&raw);
}

bool SettingsDialog::rollbackVaultChanges(QString *error)
{
    if (error)
        error->clear();
    if (!vault_) {
        vaultMutated_ = false;
        return true;
    }
    bool ok = true;
    QString reason;
    if (vaultMutated_) {
        if (!vaultBackupCaptured_) {
            reason = QStringLiteral("未能读取保险库初始快照，无法回滚设置期间所做的修改。%1")
                         .arg(vaultSnapshotError_);
            ok = false;
        } else {
            const QString path = vault_->filePath();
            QLockFile vaultLock(path + QStringLiteral(".lock"));
            vaultLock.setStaleLockTime(30000);
            if (!vaultLock.tryLock(2000)) {
                reason = QStringLiteral("无法锁定保险库，未执行回滚以避免并发写入冲突。");
                ok = false;
            } else {
                const bool currentExists =
                    QFileInfo::exists(path) || QFileInfo(path).isSymLink();
                QByteArray currentRaw;
                QString readError;
                QByteArray currentHash;
                bool currentReadable = false;
                if (currentExists) {
                    currentReadable = readRegularFileBounded(
                        path, kMaxVaultBackupBytes, &currentRaw, &readError);
                    if (currentReadable) {
                        currentHash =
                            QCryptographicHash::hash(currentRaw, QCryptographicHash::Sha256);
                    }
                }
                cleanseByteArray(&currentRaw);
                const bool matches = vaultDiskStateKnown_
                    && currentExists == vaultExpectedExists_
                    && (!vaultExpectedExists_
                        || (currentReadable && currentHash == vaultDiskHash_));
                if (!matches) {
                    reason = QStringLiteral(
                        "保险库在设置期间被其他连接或进程修改。为避免覆盖最新数据，"
                        "已保留磁盘内容并锁定保险库，请重新解锁后确认修改。");
                    ok = false;
                } else if (vaultFileExisted_) {
                    QSaveFile file(path);
                    if (!file.open(QIODevice::WriteOnly)) {
                        reason = QStringLiteral("无法恢复保险库文件：%1").arg(file.errorString());
                        ok = false;
                    } else if (!file.setPermissions(QFileDevice::ReadOwner
                                                    | QFileDevice::WriteOwner)
                               || file.write(vaultFileBackup_) != vaultFileBackup_.size()
                               || !file.commit()) {
                        file.cancelWriting();
                        reason = QStringLiteral("无法恢复保险库文件：%1").arg(file.errorString());
                        ok = false;
                    }
                } else if (currentExists) {
                    if (!QFile::remove(path)) {
                        reason = QStringLiteral("无法删除设置期间创建的保险库文件。");
                        ok = false;
                    }
                }
            }
        }
        vault_->lock();
    }
    vaultMutated_ = false;
    vaultBackupCaptured_ = false;
    vaultDiskStateKnown_ = false;
    vaultExpectedExists_ = false;
    vaultDiskHash_.clear();
    vaultSnapshotError_.clear();
    cleanseByteArray(&vaultFileBackup_);
    if (!ok && error)
        *error = reason;
    return ok;
}

void SettingsDialog::addProfile()
{
    SshProfile fresh;
    QPointer<SettingsDialog> self(this);
    ProfileEditorDialog dialog(fresh, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles));
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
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

void SettingsDialog::importProfiles()
{
    const SshConfigImportResult result = discoverSshConfigAliases();
    if (!result.ok) {
        ZDialog::warning(this, QStringLiteral("无法读取 SSH 配置"), result.error);
        return;
    }

    QVector<SshConfigAliasInfo> available;
    for (const SshConfigAliasInfo &alias : result.aliases) {
        bool exists = false;
        for (const SshProfile &profile : data_.profiles) {
            if (profile.host.compare(alias.alias, Qt::CaseInsensitive) == 0
                || profile.name.compare(alias.alias, Qt::CaseInsensitive) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists)
            available.append(alias);
    }
    if (available.isEmpty()) {
        if (result.aliases.isEmpty()) {
            ZDialog::information(this, QStringLiteral("从 SSH 配置导入"),
                                 QStringLiteral("没有在这份 SSH 配置中找到可导入的 Host 别名。"));
        } else {
            ZDialog::information(
                this, QStringLiteral("从 SSH 配置导入"),
                QStringLiteral("发现 %1 个 Host 别名，但都已存在于 SSH 主机列表中。")
                    .arg(result.aliases.size()));
        }
        return;
    }

    QPointer<SettingsDialog> self(this);
    SshConfigImportDialog dialog(available, result.files);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    const QStringList selected = dialog.selectedAliases();
    if (selected.isEmpty())
        return;
    for (const QString &alias : selected) {
        SshProfile profile;
        profile.id = ConfigStore::newId();
        profile.name = alias;
        profile.group = QStringLiteral("SSH 配置");
        profile.host = alias;
        profile.backend = QStringLiteral("openssh");
        profile.authMethod = QStringLiteral("auto");
        data_.profiles.append(profile);
    }
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::editProfile(int index)
{
    if (index < 0 || index >= data_.profiles.size())
        return;
    QPointer<SettingsDialog> self(this);
    const QString profileId = data_.profiles.at(index).id;
    ProfileEditorDialog dialog(data_.profiles.at(index), data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles));
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    int currentIndex = -1;
    for (int i = 0; i < data_.profiles.size(); ++i) {
        if (data_.profiles.at(i).id == profileId) {
            currentIndex = i;
            break;
        }
    }
    if (currentIndex < 0)
        return;
    data_.profiles[currentIndex] = dialog.profile();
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
    int referencedTunnels = 0;
    int activeTunnels = 0;
    for (const SshTunnel &tunnel : data_.tunnels) {
        if (tunnel.profileId != profile.id)
            continue;
        ++referencedTunnels;
        if (tunnelManager_ && tunnelManager_->isActive(tunnel.id))
            ++activeTunnels;
    }
    QString text;
    if (referencedTunnels > 0) {
        text = QStringLiteral(
            "SSH 主机“%1”正被 %2 条 SSH 隧道引用。删除主机会同时删除这些隧道%3；"
            "已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。是否继续？")
                   .arg(profile.name)
                   .arg(referencedTunnels)
                   .arg(activeTunnels > 0
                            ? QStringLiteral("，其中 %1 条正在运行的隧道将在保存后停止")
                                  .arg(activeTunnels)
                            : QString());
    } else {
        text = QStringLiteral(
            "确定删除 SSH 主机“%1”吗？已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。")
                   .arg(profile.name);
    }
    QPointer<SettingsDialog> self(this);
    if (!confirm(this, QStringLiteral("删除 SSH 主机"), text, QStringLiteral("删除"))
        || !self) {
        return;
    }
    int currentIndex = -1;
    for (int i = 0; i < data_.profiles.size(); ++i) {
        if (data_.profiles.at(i).id == profile.id) {
            currentIndex = i;
            break;
        }
    }
    if (currentIndex < 0)
        return;
    data_.profiles.removeAt(currentIndex);
    for (int i = data_.tunnels.size() - 1; i >= 0; --i) {
        if (data_.tunnels.at(i).profileId == profile.id)
            data_.tunnels.removeAt(i);
    }
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::addJumpHost()
{
    JumpHost fresh;
    QPointer<SettingsDialog> self(this);
    JumpHostEditorDialog dialog(fresh);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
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
    QPointer<SettingsDialog> self(this);
    const QString jumpId = data_.jumpHosts.at(index).id;
    JumpHostEditorDialog dialog(data_.jumpHosts.at(index));
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    int currentIndex = -1;
    for (int i = 0; i < data_.jumpHosts.size(); ++i) {
        if (data_.jumpHosts.at(i).id == jumpId) {
            currentIndex = i;
            break;
        }
    }
    if (currentIndex < 0)
        return;
    data_.jumpHosts[currentIndex] = dialog.jumpHost();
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
    QPointer<SettingsDialog> self(this);
    if (!confirm(this, QStringLiteral("删除跳板机"), text, QStringLiteral("删除"))
        || !self) {
        return;
    }
    int currentIndex = -1;
    for (int i = 0; i < data_.jumpHosts.size(); ++i) {
        if (data_.jumpHosts.at(i).id == jump.id) {
            currentIndex = i;
            break;
        }
    }
    if (currentIndex < 0)
        return;
    data_.jumpHosts.removeAt(currentIndex);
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

void SettingsDialog::done(int result)
{
    if (connectionTester_)
        connectionTester_->cancel();
    QPointer<SettingsDialog> self(this);
    if (result == QDialog::Accepted) {
        vaultMutated_ = false;
        vaultBackupCaptured_ = false;
        vaultDiskStateKnown_ = false;
        vaultExpectedExists_ = false;
        vaultDiskHash_.clear();
        cleanseByteArray(&vaultFileBackup_);
    } else {
        QString rollbackError;
        if (!rollbackVaultChanges(&rollbackError) && !rollbackError.isEmpty()) {
            if (self)
                ZDialog::warning(self.data(), QStringLiteral("无法回滚保险库修改"), rollbackError);
            if (!self)
                return;
        }
    }
    ZDialog::done(result);
}

void SettingsDialog::closeEvent(QCloseEvent *event)
{
    if (connectionTester_)
        connectionTester_->cancel();
    ZDialog::closeEvent(event);
}

void SettingsDialog::save()
{
    QStringList conflicts;
    const QVector<ShortcutSpec> specs = shortcutSpecs();
    for (int i = 0; i < specs.size(); ++i) {
        const ShortcutSpec &first = specs.at(i);
        const QStringList firstKeys =
            effectiveShortcutKeys(first.id, data_.shortcuts.value(first.id));
        for (int j = i + 1; j < specs.size(); ++j) {
            const ShortcutSpec &second = specs.at(j);
            if (shortcutKeysConflict(
                    firstKeys,
                    effectiveShortcutKeys(second.id, data_.shortcuts.value(second.id)))) {
                conflicts.append(QStringLiteral("“%1”与“%2”").arg(first.title, second.title));
                if (conflicts.size() >= 5)
                    break;
            }
        }
        if (conflicts.size() >= 5)
            break;
    }
    if (!conflicts.isEmpty()) {
        if (conflicts.size() >= 5)
            conflicts.append(QStringLiteral("…"));
        QPointer<SettingsDialog> self(this);
        if (!ZDialog::confirm(
                this, QStringLiteral("快捷键冲突"),
                QStringLiteral("以下快捷键组合存在冲突：\n%1\n\n仍要保存吗？")
                    .arg(conflicts.join(QLatin1Char('\n'))),
                QStringLiteral("仍然保存"))
            || !self) {
            return;
        }
    }
    ConfigStore::normalize(&data_);
    accept();
}

} // namespace zerminal
