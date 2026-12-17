#pragma once

#include "core/Models.h"

#include <QDialog>
#include <QPixmap>

class QFrame;
class QLineEdit;
class QListWidget;
class QShowEvent;
class QMouseEvent;
class QKeyEvent;
class QEvent;

namespace zerminal {

/// Tabby-style profile selector: a dimmed modal with a search field, grouped
/// profile rows and management actions. It replaces the old anchored menu.
class ProfileSelectorDialog : public QDialog {
    Q_OBJECT

public:
    enum class Choice {
        None,
        Profile,
        CreateProfile,
        ManageProfiles,
        QuickConnect,
        Tunnels,
    };

    explicit ProfileSelectorDialog(const QVector<SshProfile> &profiles,
                                   QWidget *parent = nullptr);

    Choice choice() const { return choice_; }
    QString profileId() const { return profileId_; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    enum ItemKind {
        GroupHeader = 0,
        ProfileRow,
        CreateRow,
        ManageRow,
        SeparatorRow,
        EmptyRow,
        QuickConnectRow,
        TunnelRow,
    };

    void rebuild(const QString &filter);
    void addGroup(const QString &title, const QVector<SshProfile> &profiles,
                  const QString &filter);
    void addAction(ItemKind kind, const QString &title, const QString &searchText);
    void activateRow(int row);
    void activateCurrent();
    void moveSelection(int delta);
    void updatePanelSize();
    int firstSelectableRow(int start = 0, int step = 1) const;

    QVector<SshProfile> profiles_;
    QStringList groups_;
    QFrame *panel_ = nullptr;
    QLineEdit *search_ = nullptr;
    QListWidget *list_ = nullptr;

    Choice choice_ = Choice::None;
    QPixmap backdrop_;
    QString profileId_;
    bool sized_ = false;
};

} // namespace zerminal
