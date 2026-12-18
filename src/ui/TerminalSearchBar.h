#pragma once

#include <QWidget>

class QAction;
class QCheckBox;
class QLabel;
class QLineEdit;
class QKeyEvent;
class QPushButton;

namespace zerminal {

/// Inline search bar placed above a terminal pane's content area.
class TerminalSearchBar : public QWidget {
    Q_OBJECT

public:
    explicit TerminalSearchBar(QWidget *parent = nullptr);

    void focusSearch();
    void setSearchStatus(int currentMatch, int matchCount);
    void setSearchError(const QString &error);
    QString searchText() const;
    bool caseSensitive() const;
    bool regexMode() const;

signals:
    void searchTextChanged(const QString &text, bool caseSensitive, bool regexMode);
    void findNextRequested();
    void findPreviousRequested();
    void closeRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    void updateStatusLabel();

    QLineEdit *edit_ = nullptr;
    QAction *clearAction_ = nullptr;
    QLabel *status_ = nullptr;
    QCheckBox *caseCheck_ = nullptr;
    QCheckBox *regexCheck_ = nullptr;
    int currentMatch_ = 0;
    int matchCount_ = 0;
    QString error_;
};

} // namespace zerminal
