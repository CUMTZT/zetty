#pragma once

#include <QString>
#include <QWidget>

class QMenu;
class QPushButton;

namespace zerminal {

/// Tabby-style start page shown whenever no terminal tabs are open.
class HomePage : public QWidget {
    Q_OBJECT

public:
    explicit HomePage(QWidget *parent = nullptr);

    void focusDefaultAction();

signals:
    void newTerminalRequested();
    void wslRequested(const QString &distribution);
    void profilesRequested();
    void settingsRequested();
    void shortcutsRequested();
    void aboutRequested();

private:
    void refreshIcons();

    QPushButton *newTerminalButton_ = nullptr;
    QPushButton *wslButton_ = nullptr;
    QMenu *wslMenu_ = nullptr;
    QPushButton *profilesButton_ = nullptr;
    QPushButton *settingsButton_ = nullptr;
    QPushButton *shortcutsButton_ = nullptr;
    QPushButton *aboutButton_ = nullptr;
};

} // namespace zerminal
