#include "ui/HomePage.h"

#include "Version.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QSizePolicy>
#include <QVariant>
#include <QVBoxLayout>

namespace zerminal {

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
    logo->setPixmap(QIcon(QStringLiteral(":/icons/zerminal.png")).pixmap(QSize(112, 112)));
    logo->setFixedHeight(112);
    centerLayout->addWidget(logo);

    auto *title = new QLabel(QStringLiteral("zerminal"), center);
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

    newTerminalButton_ = makeActionButton(actions, QStringLiteral("新建本地终端"));
    profilesButton_ = makeActionButton(actions, QStringLiteral("配置与连接"));
    settingsButton_ = makeActionButton(actions, QStringLiteral("设置"));
    actionsLayout->addWidget(newTerminalButton_);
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
    shortcutsButton_ = makeFooterLink(footer, QStringLiteral("快捷键"));
    aboutButton_ = makeFooterLink(footer, QStringLiteral("关于"));
    footerLayout->addWidget(shortcutsButton_);
    footerLayout->addWidget(aboutButton_);
    footerLayout->addStretch(1);
    auto *version = new QLabel(
        QStringLiteral("版本 %1").arg(QStringLiteral(ZERMINAL_VERSION_STRING)), footer);
    version->setProperty("role", QStringLiteral("hint"));
    footerLayout->addWidget(version);
    root->addWidget(footer);

    connect(newTerminalButton_, &QPushButton::clicked, this,
            &HomePage::newTerminalRequested);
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

} // namespace zerminal
