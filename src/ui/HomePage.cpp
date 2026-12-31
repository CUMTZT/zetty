#include "ui/HomePage.h"

#include "Version.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"

#ifdef Q_OS_WIN
#include "core/Wsl.h"
#include <QAction>
#include <QMenu>
#endif

#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QSizePolicy>
#include <QVariant>
#include <QVBoxLayout>
#include <QCoreApplication>

namespace zetty {

namespace {

QPushButton *makeActionButton(QWidget *parent, const QString &text)
{
    auto *button = new QPushButton(text, parent);
    button->setProperty("role", QStringLiteral("homeAction"));
    button->setIconSize(QSize(20, 20));
    button->setCursor(Qt::PointingHandCursor);
    button->setAutoDefault(false);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return button;
}

QPushButton *makeFooterLink(QWidget *parent, const QString &text)
{
    auto *button = new QPushButton(text, parent);
    button->setProperty("role", QStringLiteral("homeFooterLink"));
    button->setIconSize(QSize(16, 16));
    button->setCursor(Qt::PointingHandCursor);
    button->setAutoDefault(false);
    button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return button;
}

} // namespace

HomePage::HomePage(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("homePage"));
    setAttribute(Qt::WA_StyledBackground, true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 24, 0, 0);
    root->setSpacing(0);

    auto *center = new QWidget(this);
    center->setFixedWidth(360);
    auto *centerLayout = new QVBoxLayout(center);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(0);

    auto *logo = new QLabel(center);
    logo->setAlignment(Qt::AlignCenter);
    logo->setPixmap(QIcon(QStringLiteral(":/icons/zetty.png")).pixmap(QSize(112, 112)));
    logo->setFixedHeight(112);
    centerLayout->addWidget(logo);

    auto *title = new QLabel(QStringLiteral("Zetty"), center);
    title->setObjectName(QStringLiteral("homeTitle"));
    title->setAlignment(Qt::AlignCenter);
    title->setFont(uiFont(32, QFont::Normal));
    centerLayout->addSpacing(14);
    centerLayout->addWidget(title);
    centerLayout->addSpacing(50);

    auto *actions = new QFrame(center);
    actions->setObjectName(QStringLiteral("homeActions"));
    auto *actionsLayout = new QVBoxLayout(actions);
    actionsLayout->setContentsMargins(6, 6, 6, 6);
    actionsLayout->setSpacing(2);

    newTerminalButton_ = makeActionButton(actions, QCoreApplication::translate("zetty", "新建本地终端"));
    actionsLayout->addWidget(newTerminalButton_);
#ifdef Q_OS_WIN
    wslButton_ = makeActionButton(actions, QCoreApplication::translate("zetty", "打开 WSL"));
    wslButton_->setObjectName(QStringLiteral("homeWslButton"));
    actionsLayout->addWidget(wslButton_);
#endif
    profilesButton_ = makeActionButton(
        actions,
        QCoreApplication::translate("zetty", "配置与连接").replace(QLatin1Char('&'), QStringLiteral("&&")));
    settingsButton_ = makeActionButton(actions, QCoreApplication::translate("zetty", "设置"));
    actionsLayout->addWidget(profilesButton_);
    actionsLayout->addWidget(settingsButton_);
    centerLayout->addWidget(actions);

    auto *centerRow = new QHBoxLayout;
    centerRow->setContentsMargins(0, 0, 0, 0);
    centerRow->addStretch(1);
    centerRow->addWidget(center);
    centerRow->addStretch(1);

    root->addStretch(1);
    root->addLayout(centerRow);
    root->addStretch(1);

    auto *footer = new QFrame(this);
    footer->setObjectName(QStringLiteral("homeFooter"));
    footer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    footer->setFixedHeight(56);
    auto *footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(18, 8, 18, 8);
    footerLayout->setSpacing(4);
    shortcutsButton_ = makeFooterLink(footer, QCoreApplication::translate("zetty", "快捷键"));
    aboutButton_ = makeFooterLink(footer, QCoreApplication::translate("zetty", "关于"));
    footerLayout->addWidget(shortcutsButton_);
    footerLayout->addWidget(aboutButton_);
    footerLayout->addStretch(1);
    auto *version = new QLabel(
        QCoreApplication::translate("zetty", "版本 %1").arg(QStringLiteral(ZETTY_VERSION_STRING)), footer);
    version->setProperty("role", QStringLiteral("hint"));
    footerLayout->addWidget(version);
    root->addWidget(footer);

    connect(newTerminalButton_, &QPushButton::clicked, this,
            &HomePage::newTerminalRequested);
#ifdef Q_OS_WIN
    wslMenu_ = new QMenu(wslButton_);
    wslMenu_->setObjectName(QStringLiteral("homeWslMenu"));
    connect(wslButton_, &QPushButton::clicked, this, [this]() {
        wslMenu_->clear();
        const QStringList names = Wsl::distributions();
        if (names.isEmpty()) {
            wslMenu_->addAction(QCoreApplication::translate("zetty", "未检测到 WSL 发行版"))->setEnabled(false);
        } else {
            for (const QString &name : names) {
                QString label = QStringLiteral("WSL · %1").arg(name);
                label.replace(QLatin1Char('&'), QStringLiteral("&&"));
                wslMenu_->addAction(label)->setData(name);
            }
        }
        wslMenu_->setMinimumWidth(wslButton_->width());
        wslMenu_->popup(wslButton_->mapToGlobal(QPoint(0, wslButton_->height())));
    });
    connect(wslMenu_, &QMenu::triggered, this, [this](QAction *action) {
        const QString distribution = action->data().toString();
        if (!distribution.isEmpty())
            emit wslRequested(distribution);
    });
#endif
    connect(profilesButton_, &QPushButton::clicked, this, &HomePage::profilesRequested);
    connect(settingsButton_, &QPushButton::clicked, this, &HomePage::settingsRequested);
    connect(shortcutsButton_, &QPushButton::clicked, this, &HomePage::shortcutsRequested);
    connect(aboutButton_, &QPushButton::clicked, this, &HomePage::aboutRequested);

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        refreshIcons();
        update();
    });
    refreshIcons();
}

void HomePage::refreshIcons()
{
    const Theme &t = theme();
    if (newTerminalButton_)
        newTerminalButton_->setIcon(makeIcon(IconType::Plus, t.textSecondary, 20));
    if (wslButton_)
        wslButton_->setIcon(makeIcon(IconType::Terminal, t.textSecondary, 20));
    if (profilesButton_)
        profilesButton_->setIcon(makeIcon(IconType::Connections, t.textSecondary, 20));
    if (settingsButton_)
        settingsButton_->setIcon(makeIcon(IconType::Settings, t.textSecondary, 20));
    if (shortcutsButton_)
        shortcutsButton_->setIcon(makeIcon(IconType::Keyboard, t.textSecondary, 16));
    if (aboutButton_)
        aboutButton_->setIcon(makeIcon(IconType::Info, t.textSecondary, 16));
}

void HomePage::focusDefaultAction()
{
    if (newTerminalButton_ && isVisible())
        newTerminalButton_->setFocus(Qt::OtherFocusReason);
}

} // namespace zetty
