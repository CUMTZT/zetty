#include "ui/TerminalSearchBar.h"

#include "ui/IconButton.h"
#include "ui/Theme.h"

#include <QAction>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QCoreApplication>

namespace zetty {

TerminalSearchBar::TerminalSearchBar(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("terminalSearchBar"));
    setAttribute(Qt::WA_StyledBackground, true);
    setAccessibleName(QCoreApplication::translate("zetty", "终端查找栏"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(2, 4, 2, 4);
    layout->setSpacing(1);

    edit_ = new QLineEdit(this);
    edit_->setObjectName(QStringLiteral("terminalSearchEdit"));
    edit_->setAccessibleName(QCoreApplication::translate("zetty", "在终端中查找"));
    edit_->setPlaceholderText(QCoreApplication::translate("zetty", "在终端中查找"));
    edit_->setClearButtonEnabled(false);
    edit_->setMaxLength(512);
    edit_->setMinimumWidth(36);
    edit_->setToolTip(
        QCoreApplication::translate("zetty", "回车查找下一个，Shift+回车查找上一个，Esc 关闭"));
    edit_->installEventFilter(this);
    clearAction_ = edit_->addAction(
        makeIcon(IconType::Close, theme().textSecondary, 14),
        QLineEdit::TrailingPosition);
    clearAction_->setToolTip(QCoreApplication::translate("zetty", "清空查找内容"));
    clearAction_->setVisible(false);
    connect(clearAction_, &QAction::triggered, this, [this]() {
        edit_->clear();
        edit_->setFocus(Qt::OtherFocusReason);
    });
    connect(edit_, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (clearAction_)
            clearAction_->setVisible(!text.isEmpty());
    });
    layout->addWidget(edit_, 1);

    status_ = new QLabel(QStringLiteral("0/0"), this);
    status_->setObjectName(QStringLiteral("terminalSearchStatus"));
    status_->setProperty("role", QStringLiteral("hint"));
    status_->setAlignment(Qt::AlignCenter);
    status_->setMinimumWidth(22);
    layout->addWidget(status_);

    caseCheck_ = new QCheckBox(QStringLiteral("Aa"), this);
    caseCheck_->setObjectName(QStringLiteral("terminalSearchCaseCheck"));
    caseCheck_->setAccessibleName(QCoreApplication::translate("zetty", "区分大小写"));
    caseCheck_->setToolTip(QCoreApplication::translate("zetty", "区分大小写"));
    layout->addWidget(caseCheck_);

    regexCheck_ = new QCheckBox(QStringLiteral(".*"), this);
    regexCheck_->setObjectName(QStringLiteral("terminalSearchRegexCheck"));
    regexCheck_->setAccessibleName(QCoreApplication::translate("zetty", "使用正则表达式"));
    regexCheck_->setToolTip(QCoreApplication::translate("zetty", "使用正则表达式"));
    layout->addWidget(regexCheck_);

    auto *previous = new IconButton(IconType::ChevronUp, IconButton::Variant::Normal,
                                    QSize(22, 22), this);
    previous->setObjectName(QStringLiteral("terminalSearchPreviousButton"));
    previous->setAccessibleName(QCoreApplication::translate("zetty", "上一个匹配"));
    previous->setToolTip(QCoreApplication::translate("zetty", "上一个匹配（Shift+回车）"));
    previous->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(previous);
    connect(previous, &QAbstractButton::clicked, this, [this]() {
        emit findPreviousRequested();
        edit_->setFocus(Qt::OtherFocusReason);
    });

    auto *next = new IconButton(IconType::ChevronDown, IconButton::Variant::Normal,
                                QSize(22, 22), this);
    next->setObjectName(QStringLiteral("terminalSearchNextButton"));
    next->setAccessibleName(QCoreApplication::translate("zetty", "下一个匹配"));
    next->setToolTip(QCoreApplication::translate("zetty", "下一个匹配（回车）"));
    next->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(next);
    connect(next, &QAbstractButton::clicked, this, [this]() {
        emit findNextRequested();
        edit_->setFocus(Qt::OtherFocusReason);
    });

    auto *close = new IconButton(IconType::Close, IconButton::Variant::Normal,
                                 QSize(22, 22), this);
    close->setObjectName(QStringLiteral("terminalSearchCloseButton"));
    close->setAccessibleName(QCoreApplication::translate("zetty", "关闭查找栏"));
    close->setToolTip(QCoreApplication::translate("zetty", "关闭查找栏（Esc）"));
    close->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(close);
    connect(close, &QAbstractButton::clicked, this, [this]() { emit closeRequested(); });

    connect(edit_, &QLineEdit::textChanged, this, [this](const QString &text) {
        emit searchTextChanged(text, caseCheck_->isChecked(), regexCheck_->isChecked());
    });
    connect(caseCheck_, &QCheckBox::toggled, this, [this]() {
        emit searchTextChanged(edit_->text(), caseCheck_->isChecked(),
                               regexCheck_->isChecked());
    });
    connect(regexCheck_, &QCheckBox::toggled, this, [this]() {
        emit searchTextChanged(edit_->text(), caseCheck_->isChecked(),
                               regexCheck_->isChecked());
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        if (clearAction_)
            clearAction_->setIcon(makeIcon(IconType::Close, theme().textSecondary, 14));
    });
}

void TerminalSearchBar::focusSearch()
{
    edit_->setFocus(Qt::ShortcutFocusReason);
    edit_->selectAll();
}

void TerminalSearchBar::setSearchStatus(int currentMatch, int matchCount)
{
    currentMatch_ = currentMatch;
    matchCount_ = matchCount;
    updateStatusLabel();
}

void TerminalSearchBar::setSearchError(const QString &error)
{
    error_ = error;
    updateStatusLabel();
}

QString TerminalSearchBar::searchText() const
{
    return edit_->text();
}

bool TerminalSearchBar::caseSensitive() const
{
    return caseCheck_->isChecked();
}

bool TerminalSearchBar::regexMode() const
{
    return regexCheck_->isChecked();
}

void TerminalSearchBar::updateStatusLabel()
{
    if (!error_.isEmpty()) {
        status_->setText(QCoreApplication::translate("zetty", "正则错误"));
        status_->setToolTip(error_);
        return;
    }
    status_->setToolTip(QString());
    if (currentMatch_ <= 0 || matchCount_ <= 0)
        status_->setText(QStringLiteral("0/0"));
    else
        status_->setText(QStringLiteral("%1/%2").arg(currentMatch_).arg(matchCount_));
}

bool TerminalSearchBar::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == edit_ && event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Escape) {
            emit closeRequested();
            return true;
        }
        if (keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter) {
            if (keyEvent->modifiers() & Qt::ShiftModifier)
                emit findPreviousRequested();
            else
                emit findNextRequested();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TerminalSearchBar::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        emit closeRequested();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace zetty
