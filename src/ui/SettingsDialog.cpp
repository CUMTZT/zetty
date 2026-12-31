#include "ui/SettingsDialog.h"
#include "ui/SettingsWidgets.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/I18n.h"
#ifdef Q_OS_WIN
#include "core/Wsl.h"
#include <QSignalBlocker>
#endif
#include "core/CredentialVault.h"
#include "core/UpdateChecker.h"
#include "core/QtCompat.h"
#include "core/ShortcutModel.h"
#include "core/SshConnectionTester.h"
#include "core/SshTunnelManager.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"
#include "ui_SettingsAppearancePage.h"
#include "ui_SettingsTerminalPage.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QUrl>
#include <memory>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QVariant>
#include <QCoreApplication>

namespace zetty {

using namespace settings_ui;

SettingsDialog::SettingsDialog(const AppConfigData &config, CredentialVault *vault,
                               const QString &configDir, QWidget *parent, const QString &initialPage,
                               SshPromptHandler promptHandler, SshTunnelManager *tunnelManager)
    : ZDialog(QCoreApplication::translate("zetty", "设置"), parent)
    , data_(config)
    , vault_(vault)
    , vaultTransaction_(vault)
    , configDir_(configDir)
    , promptHandler_(std::move(promptHandler))
    , tunnelManager_(tunnelManager)
{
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
                    if (button->text() == QCoreApplication::translate("zetty", "测试中…"))
                        button->setText(QCoreApplication::translate("zetty", "测试"));
                }
                if (success)
                    ZDialog::information(this, QCoreApplication::translate("zetty", "连接成功"), message);
                else if (needsInteraction)
                    ZDialog::information(this, QCoreApplication::translate("zetty", "需要交互认证"), message);
                else
                    ZDialog::warning(this, QCoreApplication::translate("zetty", "连接失败"), message);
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
        {QCoreApplication::translate("zetty", "外观"), IconType::Palette},
        {QCoreApplication::translate("zetty", "终端与启动"), IconType::Terminal},
        {QStringLiteral("SFTP"), IconType::FolderOpen},
        {QCoreApplication::translate("zetty", "SSH 主机"), IconType::Server},
        {QCoreApplication::translate("zetty", "跳板机"), IconType::Shield},
        {QCoreApplication::translate("zetty", "密码保险库"), IconType::Vault},
        {QCoreApplication::translate("zetty", "快捷键"), IconType::Keyboard},
        {QCoreApplication::translate("zetty", "关于"), IconType::Info},
    };
    for (int i = 0; i < navItems.size(); ++i) {
        QPushButton *button = makeNavButton(navItems.at(i).first, navItems.at(i).second, i);
        button->setMinimumHeight(40);
        navLayout->addWidget(button);
        navButtons_.append(button);
    }
    int navWidth = 184;
    for (QPushButton *button : navButtons_) {
        button->ensurePolished();
        // Reserve space for navLayout margins (12 + 12), border, and checked bold weight.
        navWidth = qMax(navWidth, button->sizeHint().width() + 40);
    }
    nav->setFixedWidth(navWidth);
    setMinimumWidth(qMax(864, navWidth + 680));
    navLayout->addStretch(1);

    auto *bodyRow = new QWidget(this);
    auto *bodyRowLayout = new QHBoxLayout(bodyRow);
    bodyRowLayout->setContentsMargins(0, 0, 0, 0);
    bodyRowLayout->setSpacing(0);
    bodyRowLayout->addWidget(nav);
    bodyRowLayout->addWidget(pages_, 1);
    bodyLayout()->addWidget(bodyRow);

    footerLayout()->setContentsMargins(24, 14, 24, 14);
    auto *version = hintLabel(QStringLiteral("Zetty  %1").arg(QStringLiteral(ZETTY_VERSION_STRING)), this);
    version->setContentsMargins(12, 0, 12, 0);
    footerLayout()->addWidget(version);
    footerLayout()->addStretch(1);
    auto *cancel = new QPushButton(QCoreApplication::translate("zetty", "取消"), this);
    cancel->setProperty("role", "ghost");
    cancel->setAutoDefault(false);
    auto *saveButton = new QPushButton(
        QCoreApplication::translate("zetty", "保存并应用").replace(QLatin1Char('&'), QStringLiteral("&&")),
        this);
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
    QString label = text;
    label.replace(QLatin1Char('&'), QStringLiteral("&&"));
    auto *button = new QPushButton(QStringLiteral("  ") + label, this);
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
    themeGrid->setVerticalSpacing(10);
    themeCards_.clear();

    QVector<Theme> displayThemes;
    Theme systemPreview = ThemeManager::instance().byId(ThemeManager::systemThemeId());
    systemPreview.id = ThemeManager::systemThemeId();
    systemPreview.name = QCoreApplication::translate("zetty", "跟随系统");
    systemPreview.description = QCoreApplication::translate(
        "zetty", "跟随系统深色/浅色模式自动切换（深色：Tabby Dark，浅色：日光）");
    displayThemes.append(systemPreview);
    for (const Theme &t : ThemeManager::instance().themes())
        displayThemes.append(t);

    constexpr int kThemeColumns = 4;
    for (int i = 0; i < displayThemes.size(); ++i) {
        const Theme &entry = displayThemes.at(i);
        auto *card = new ThemeCard(entry, ui.themeCardsHost);
        themeCards_.append(card);
        const int row = i / kThemeColumns;
        const int col = i % kThemeColumns;
        themeGrid->setColumnStretch(col, 1);
        themeGrid->addWidget(card, row, col);
        card->setChecked(entry.id == data_.appearance.themeId);
        connect(card, &QAbstractButton::clicked, this, [this, card, id = entry.id]() {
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
    ui.cursorStyleCombo->addItem(QCoreApplication::translate("zetty", "方块"), QStringLiteral("block"));
    ui.cursorStyleCombo->addItem(QCoreApplication::translate("zetty", "竖线"), QStringLiteral("bar"));
    ui.cursorStyleCombo->addItem(QCoreApplication::translate("zetty", "下划线"), QStringLiteral("underline"));
    ui.cursorStyleCombo->setCurrentIndex(qMax(
        0, ui.cursorStyleCombo->findData(
               ConfigStore::cursorStyleToString(data_.appearance.cursorStyle))));
    ui.cursorBlinkCheck->setChecked(data_.appearance.cursorBlink);
    ui.showStatusBarCheck->setChecked(data_.appearance.showStatusBar);
    ui.languageCombo->addItem(QCoreApplication::translate("zetty", "跟随系统"), QStringLiteral("system"));
    ui.languageCombo->addItem(QCoreApplication::translate("zetty", "简体中文"), QStringLiteral("zh_CN"));
    ui.languageCombo->addItem(QCoreApplication::translate("zetty", "繁體中文"), QStringLiteral("zh_TW"));
    ui.languageCombo->addItem(QStringLiteral("English"), QStringLiteral("en_US"));
    ui.languageCombo->setCurrentIndex(qMax(
        0, ui.languageCombo->findData(I18n::normalizeLanguage(data_.appearance.language))));
    ui.languageCombo->setMinimumWidth(160);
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
    connect(ui.showStatusBarCheck, &QCheckBox::toggled, this, [this](bool checked) {
        data_.appearance.showStatusBar = checked;
    });
    connect(ui.languageCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, combo = ui.languageCombo](int) {
                data_.appearance.language =
                    I18n::normalizeLanguage(combo->currentData().toString());
            });
    return page;
}

QWidget *SettingsDialog::buildTerminalPage()
{
    auto *page = new QWidget(this);
    Ui::SettingsTerminalPage ui;
    ui.setupUi(page);
    ui.sshGrid->setColumnStretch(2, 1);

#ifdef Q_OS_WIN
    ui.shellEdit->setPlaceholderText(QCoreApplication::translate("zetty", "留空优先使用 pwsh.exe，其次 powershell.exe 或 cmd.exe"));
    auto *environment = new QComboBox(ui.shellCard);
    environment->setObjectName(QStringLiteral("localEnvironmentCombo"));
    environment->setAccessibleName(QCoreApplication::translate("zetty", "默认终端"));
    environment->addItem(QStringLiteral("Windows Shell"), QString());
    for (const auto &name : Wsl::distributions())
        environment->addItem(QStringLiteral("WSL · %1").arg(name), name);
    const QString saved = data_.terminal.defaultWslDistribution;
    if (!saved.isEmpty() && environment->findData(saved) < 0)
        environment->addItem(QCoreApplication::translate("zetty", "WSL · %1（未安装）").arg(saved), saved);
    environment->setCurrentIndex(saved.isEmpty() ? 0 : environment->findData(saved));
    auto *row = new QHBoxLayout;
    auto *label = new QLabel(QCoreApplication::translate("zetty", "默认终端"), ui.shellCard);
    label->setProperty("role", "fieldLabel");
    label->setBuddy(environment);
    row->addWidget(label);
    row->addWidget(environment, 1);
    ui.shellCardLayout->insertLayout(0, row);

    const auto updateEnvironment = [this, environment, shell = ui.shellEdit,
                                    directory = ui.workingDirectoryEdit, hint = ui.shellHintLabel]() {
        auto &terminal = data_.terminal;
        terminal.defaultWslDistribution = environment->currentData().toString();
        const bool wsl = !terminal.defaultWslDistribution.isEmpty();
        shell->setEnabled(!wsl);
        const QSignalBlocker blocker(directory);
        directory->setText(wsl ? terminal.wslWorkingDirectory : terminal.workingDirectory);
        directory->setPlaceholderText(wsl ? QCoreApplication::translate("zetty", "Linux 绝对路径，留空使用 ~")
                                          : QCoreApplication::translate("zetty", "留空使用主目录"));
        hint->setText(wsl ? QCoreApplication::translate("zetty", "WSL 使用发行版的登录 Shell。标签栏的下拉菜单可切换终端环境。")
                          : QCoreApplication::translate("zetty", "默认 Shell 与启动目录在新建本地终端时生效。"));
    };
    updateEnvironment();
    connect(environment, QOverload<int>::of(&QComboBox::currentIndexChanged), this, updateEnvironment);
#else
    ui.workingDirectoryEdit->setText(data_.terminal.workingDirectory);
#endif
    ui.shellEdit->setText(data_.terminal.shell);
    ui.scrollbackSpin->setValue(data_.terminal.scrollbackLines);
    ui.copyOnSelectCheck->setChecked(data_.terminal.copyOnSelect);
    ui.rightClickPasteCheck->setChecked(data_.terminal.rightClickPaste);
    ui.stickyCommandHeaderCheck->setChecked(data_.terminal.stickyCommandHeader);
    ui.allowOsc52ClipboardCheck->setChecked(data_.terminal.allowOsc52Clipboard);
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
            [this](const QString &text) {
#ifdef Q_OS_WIN
                if (!data_.terminal.defaultWslDistribution.isEmpty()) {
                    data_.terminal.wslWorkingDirectory = text.trimmed();
                    return;
                }
#endif
                data_.terminal.workingDirectory = text.trimmed();
            });
    connect(ui.scrollbackSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.terminal.scrollbackLines = value; });
    connect(ui.copyOnSelectCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.terminal.copyOnSelect = checked; });
    connect(ui.rightClickPasteCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.terminal.rightClickPaste = checked; });
    connect(ui.stickyCommandHeaderCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.terminal.stickyCommandHeader = checked; });
    connect(ui.allowOsc52ClipboardCheck, &QCheckBox::toggled, this,
            [this](bool checked) { data_.terminal.allowOsc52Clipboard = checked; });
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

    ui.localProxyTypeCombo->addItem(QStringLiteral("HTTP"),
                                    proxyTypeToString(ProxyType::Http));
    ui.localProxyTypeCombo->addItem(QCoreApplication::translate("zetty", "SOCKS5（socks5h，代理端解析 DNS）"),
                                    proxyTypeToString(ProxyType::Socks5));
    const int initialTypeIndex = ui.localProxyTypeCombo->findData(
        proxyTypeToString(data_.terminal.localProxyType));
    ui.localProxyTypeCombo->setCurrentIndex(qMax(0, initialTypeIndex));
    ui.localProxyEnabledCheck->setChecked(data_.terminal.localProxyEnabled);
    ui.localProxyHostEdit->setText(data_.terminal.localProxyHost);
    ui.localProxyPortSpin->setValue(qBound(1, data_.terminal.localProxyPort, 65535));
    ui.localProxyNoProxyEdit->setText(data_.terminal.localProxyNoProxy);

    QComboBox *localProxyTypeCombo = ui.localProxyTypeCombo;
    QLineEdit *localProxyHostEdit = ui.localProxyHostEdit;
    QSpinBox *localProxyPortSpin = ui.localProxyPortSpin;
    QLineEdit *localProxyNoProxyEdit = ui.localProxyNoProxyEdit;
    QLabel *localProxyHintLabel = ui.localProxyHintLabel;
    auto syncLocalProxyUi = [this, localProxyTypeCombo, localProxyHostEdit,
                             localProxyPortSpin, localProxyNoProxyEdit,
                             localProxyHintLabel]() {
        const bool enabled = data_.terminal.localProxyEnabled;
        localProxyTypeCombo->setEnabled(enabled);
        localProxyHostEdit->setEnabled(enabled);
        localProxyPortSpin->setEnabled(enabled);
        localProxyNoProxyEdit->setEnabled(enabled);
        const QString host = data_.terminal.localProxyHost.trimmed();
        const QString authority = host.contains(QLatin1Char(':'))
            ? QStringLiteral("[%1]:%2").arg(host, QString::number(data_.terminal.localProxyPort))
            : QStringLiteral("%1:%2").arg(host, QString::number(data_.terminal.localProxyPort));
        const QString scheme = data_.terminal.localProxyType == ProxyType::Socks5
            ? QStringLiteral("socks5h")
            : QStringLiteral("http");
        localProxyHintLabel->setText(
            enabled
                ? QCoreApplication::translate("zetty", "新建本地终端将自动设置 http_proxy / https_proxy / all_proxy = %1://%2（仅对新开标签生效）。")
                      .arg(scheme, authority)
                : QCoreApplication::translate("zetty", "关闭后新建本地终端不注入代理环境变量。"));
    };
    syncLocalProxyUi();

    connect(ui.localProxyEnabledCheck, &QCheckBox::toggled, this,
            [this, syncLocalProxyUi](bool checked) {
                data_.terminal.localProxyEnabled = checked;
                syncLocalProxyUi();
            });
    connect(ui.localProxyTypeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, localProxyTypeCombo, localProxyPortSpin, syncLocalProxyUi](int) {
                const ProxyType next =
                    proxyTypeFromString(localProxyTypeCombo->currentData().toString());
                data_.terminal.localProxyType = next;
                if (next == ProxyType::Socks5 && data_.terminal.localProxyPort == 17891)
                    localProxyPortSpin->setValue(1080);
                else if (next == ProxyType::Http && data_.terminal.localProxyPort == 1080)
                    localProxyPortSpin->setValue(17891);
                syncLocalProxyUi();
            });
    connect(ui.localProxyHostEdit, &QLineEdit::textChanged, this,
            [this, syncLocalProxyUi](const QString &text) {
                data_.terminal.localProxyHost = text.trimmed();
                syncLocalProxyUi();
            });
    connect(ui.localProxyPortSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this, syncLocalProxyUi](int value) {
                data_.terminal.localProxyPort = value;
                syncLocalProxyUi();
            });
    connect(ui.localProxyNoProxyEdit, &QLineEdit::textChanged, this,
            [this](const QString &text) {
                data_.terminal.localProxyNoProxy = text.trimmed();
            });
    return page;
}

QWidget *SettingsDialog::buildSftpPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("SFTP"),
                             QCoreApplication::translate("zetty", "配置 SFTP 列表默认排序、高级搜索预算和常用目录书签。"),
                             &layout);
    QFrame *card = makeCard(page);
    auto *grid = new QGridLayout(card);
    grid->setContentsMargins(16, 14, 16, 14);
    grid->setHorizontalSpacing(16);
    grid->setVerticalSpacing(10);
    grid->setColumnStretch(1, 1);

    auto *sortLabel = new QLabel(QCoreApplication::translate("zetty", "列表排序"), card);
    auto *sortCombo = new QComboBox(card);
    sortCombo->setObjectName(QStringLiteral("sftpSortFieldCombo"));
    sortCombo->addItem(QCoreApplication::translate("zetty", "名称"),
                       sftpSortFieldToString(SftpSortField::Name));
    sortCombo->addItem(QCoreApplication::translate("zetty", "大小"),
                       sftpSortFieldToString(SftpSortField::Size));
    sortCombo->addItem(QCoreApplication::translate("zetty", "修改时间"),
                       sftpSortFieldToString(SftpSortField::Modified));
    sortCombo->setCurrentIndex(
        qMax(0, sortCombo->findData(sftpSortFieldToString(data_.sftp.sortField))));
    connect(sortCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, sortCombo](int) {
                data_.sftp.sortField =
                    sftpSortFieldFromString(sortCombo->currentData().toString());
            });
    grid->addWidget(sortLabel, 0, 0);
    grid->addWidget(sortCombo, 0, 1);

    auto *ascending = new QCheckBox(QCoreApplication::translate("zetty", "按升序排列"), card);
    ascending->setObjectName(QStringLiteral("sftpSortAscendingCheck"));
    ascending->setChecked(data_.sftp.sortAscending);
    connect(ascending, &QCheckBox::toggled, this,
            [this](bool checked) { data_.sftp.sortAscending = checked; });
    grid->addWidget(ascending, 1, 1);

    auto *directoriesFirst = new QCheckBox(QCoreApplication::translate("zetty", "目录优先"), card);
    directoriesFirst->setObjectName(QStringLiteral("sftpDirectoriesFirstCheck"));
    directoriesFirst->setChecked(data_.sftp.directoriesFirst);
    connect(directoriesFirst, &QCheckBox::toggled, this,
            [this](bool checked) { data_.sftp.directoriesFirst = checked; });
    grid->addWidget(directoriesFirst, 2, 1);

    auto *searchHint = hintLabel(
        QCoreApplication::translate("zetty", "高级搜索在达到任一上限后停止，并提示结果可能不完整。"), card);
    searchHint->setWordWrap(true);
    grid->addWidget(searchHint, 3, 0, 1, 2);

    auto *maxDirectoriesLabel = new QLabel(QCoreApplication::translate("zetty", "最多扫描目录"), card);
    auto *maxDirectories = new QSpinBox(card);
    maxDirectories->setObjectName(QStringLiteral("sftpSearchMaxDirectoriesSpin"));
    maxDirectories->setRange(1, kSftpSearchDirectoriesLimit);
    maxDirectories->setValue(data_.sftp.searchMaxDirectories);
    maxDirectories->setSuffix(QCoreApplication::translate("zetty", " 个"));
    connect(maxDirectories, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.sftp.searchMaxDirectories = value; });
    grid->addWidget(maxDirectoriesLabel, 4, 0);
    grid->addWidget(maxDirectories, 4, 1);

    auto *maxEntriesLabel = new QLabel(QCoreApplication::translate("zetty", "最多检查条目"), card);
    auto *maxEntries = new QSpinBox(card);
    maxEntries->setObjectName(QStringLiteral("sftpSearchMaxEntriesSpin"));
    maxEntries->setRange(1, kSftpSearchEntriesLimit);
    maxEntries->setValue(data_.sftp.searchMaxEntries);
    maxEntries->setSuffix(QCoreApplication::translate("zetty", " 个"));
    connect(maxEntries, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.sftp.searchMaxEntries = value; });
    grid->addWidget(maxEntriesLabel, 5, 0);
    grid->addWidget(maxEntries, 5, 1);

    auto *maxResultsLabel = new QLabel(QCoreApplication::translate("zetty", "最多返回结果"), card);
    auto *maxResults = new QSpinBox(card);
    maxResults->setObjectName(QStringLiteral("sftpSearchMaxResultsSpin"));
    maxResults->setRange(1, kSftpSearchResultsLimit);
    maxResults->setValue(data_.sftp.searchMaxResults);
    maxResults->setSuffix(QCoreApplication::translate("zetty", " 条"));
    connect(maxResults, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { data_.sftp.searchMaxResults = value; });
    grid->addWidget(maxResultsLabel, 6, 0);
    grid->addWidget(maxResults, 6, 1);

    auto *bookmarkHint = hintLabel(
        QCoreApplication::translate("zetty", "在 SFTP 侧栏的路径栏书签菜单中添加当前目录，这里可以移除已有书签。"), card);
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

    auto *removeBookmarks = new QPushButton(QCoreApplication::translate("zetty", "移除所选书签"), card);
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


QWidget *SettingsDialog::buildAboutPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QCoreApplication::translate("zetty", "关于"),
                             QCoreApplication::translate("zetty", "Zetty 版本、配置文件与许可证信息。"),
                             &layout);
    QFrame *aboutCard = makeCard(page);
    auto *aboutLayout = new QVBoxLayout(aboutCard);
    aboutLayout->setContentsMargins(16, 14, 16, 14);
    aboutLayout->setSpacing(8);
    auto *name = new QLabel(QStringLiteral("Zetty %1").arg(QStringLiteral(ZETTY_VERSION_STRING)),
                            aboutCard);
    name->setFont(uiFont(16, QFont::DemiBold));
    aboutLayout->addWidget(name);
    auto *description = new QLabel(
        QCoreApplication::translate("zetty", "支持本地终端、嵌套分屏、SSH 多级跳板与 SFTP 文件传输。"),
        aboutCard);
    description->setWordWrap(true);
    aboutLayout->addWidget(description);
    auto *configPath = new QLabel(
        QCoreApplication::translate("zetty", "配置文件：%1\n密码保险库：%2")
            .arg(ConfigStore::configFilePath(configDir_), CredentialVault::vaultFilePath(configDir_)),
        aboutCard);
    configPath->setProperty("role", "hint");
    configPath->setWordWrap(true);
    configPath->setTextInteractionFlags(Qt::TextSelectableByMouse);
    aboutLayout->addWidget(configPath);
    auto *license = new QLabel(
        QCoreApplication::translate("zetty", "本程序内置 JetBrains Mono 字体，依据 SIL Open Font License 1.1 分发。"),
        aboutCard);
    license->setProperty("role", "hint");
    license->setWordWrap(true);
    aboutLayout->addWidget(license);

    auto *updateRow = new QHBoxLayout;
    updateRow->setContentsMargins(0, 6, 0, 0);
    updateRow->setSpacing(8);
    auto *checkButton = new QPushButton(QCoreApplication::translate("zetty", "检查更新"), aboutCard);
    checkButton->setObjectName(QStringLiteral("checkUpdatesButton"));
    checkButton->setProperty("role", "small");
    checkButton->setAutoDefault(false);
    auto *downloadButton = new QPushButton(QCoreApplication::translate("zetty", "下载新版本"), aboutCard);
    downloadButton->setObjectName(QStringLiteral("downloadUpdateButton"));
    downloadButton->setProperty("role", "primarySmall");
    downloadButton->setAutoDefault(false);
    downloadButton->setVisible(false);
    auto *updateStatus = new QLabel(aboutCard);
    updateStatus->setObjectName(QStringLiteral("updateStatusLabel"));
    updateStatus->setProperty("role", "hint");
    updateStatus->setWordWrap(true);
    updateRow->addWidget(checkButton);
    updateRow->addWidget(downloadButton);
    updateRow->addStretch(1);
    aboutLayout->addLayout(updateRow);
    aboutLayout->addWidget(updateStatus);

    auto *checker = new UpdateChecker(aboutCard);
    auto latestDownloadUrl = std::make_shared<QUrl>();
    connect(checkButton, &QPushButton::clicked, aboutCard,
            [checker, checkButton, downloadButton, updateStatus, latestDownloadUrl]() {
                checkButton->setEnabled(false);
                downloadButton->setVisible(false);
                latestDownloadUrl->clear();
                updateStatus->setText(QCoreApplication::translate("zetty", "正在检查更新…"));
                checker->checkForUpdates();
            });
    connect(downloadButton, &QPushButton::clicked, aboutCard,
            [latestDownloadUrl]() {
                if (latestDownloadUrl->isValid())
                    QDesktopServices::openUrl(*latestDownloadUrl);
            });
    connect(checker, &UpdateChecker::checkFinished, aboutCard,
            [checkButton, downloadButton, updateStatus, latestDownloadUrl](
                const UpdateCheckResult &result) {
                checkButton->setEnabled(true);
                if (!result.ok) {
                    updateStatus->setText(result.error);
                    return;
                }
                if (!result.updateAvailable) {
                    updateStatus->setText(
                        QCoreApplication::translate("zetty", "当前已是最新版本（%1）。").arg(result.currentVersion));
                    return;
                }
                QString text = QCoreApplication::translate("zetty", "发现新版本 %1（当前 %2）")
                                   .arg(result.latestVersion, result.currentVersion);
                if (!result.notes.isEmpty())
                    text += QStringLiteral("\n%1").arg(result.notes);
                if (result.hasAsset && result.asset.url.isValid()) {
                    *latestDownloadUrl = result.asset.url;
                    downloadButton->setVisible(true);
                } else {
                    text += QCoreApplication::translate("zetty", "\n当前平台暂未发布安装包。");
                }
                updateStatus->setText(text);
            });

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
    return vaultTransaction_.prepareMutation(error);
}

void SettingsDialog::finishVaultMutation()
{
    vaultTransaction_.finishMutation();
}

bool SettingsDialog::rollbackVaultChanges(QString *error)
{
    return vaultTransaction_.rollback(error);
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
        vaultTransaction_.commit();
    } else {
        QString rollbackError;
        if (!rollbackVaultChanges(&rollbackError) && !rollbackError.isEmpty()) {
            if (self)
                ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "无法回滚保险库修改"), rollbackError);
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
                conflicts.append(QCoreApplication::translate("zetty", "“%1”与“%2”").arg(first.title, second.title));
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
                this, QCoreApplication::translate("zetty", "快捷键冲突"),
                QCoreApplication::translate("zetty", "以下快捷键组合存在冲突：\n%1\n\n仍要保存吗？")
                    .arg(conflicts.join(QLatin1Char('\n'))),
                QCoreApplication::translate("zetty", "仍然保存"))
            || !self) {
            return;
        }
    }
    ConfigStore::normalize(&data_);
    accept();
}
} // namespace zetty
