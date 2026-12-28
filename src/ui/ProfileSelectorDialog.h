#pragma once

#include "core/Models.h"

#include <QDialog>
#include <QPointer>
#include <QPixmap>
#include <QSet>

class QFrame;
class QLineEdit;
class QListWidget;
class QShowEvent;
class QResizeEvent;
class QMouseEvent;
class QKeyEvent;
class QEvent;
class QVariantAnimation;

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
        ClearRecent,
    };

    explicit ProfileSelectorDialog(const QVector<SshProfile> &profiles,
                                   const QStringList &recentProfileIds = QStringList(),
                                   QWidget *parent = nullptr);

    Choice choice() const { return choice_; }
    QString profileId() const { return profileId_; }

    /// Non-owning host window used for the backdrop and size adaptation.
    void setAnchorWidget(QWidget *anchor) { anchor_ = anchor; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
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
        RecentProfileRow,
        ClearRecentRow,
        FolderRow,
    };

    void rebuild(const QString &filter, const QString &selectFolderKey = QString(),
                 const QString &selectProfileId = QString());
    void addGroup(const QString &title, const QVector<SshProfile> &profiles,
                  const QString &filter, ItemKind rowKind = ProfileRow, int depth = 0);
    void addFolderRow(const QString &title, const QString &folderKey,
                      int depth, bool expanded, int childCount);
    void addAction(ItemKind kind, const QString &title, const QString &searchText);
    void toggleFolder(const QString &folderKey);
    void setFolderExpanded(const QString &folderKey, bool expanded);
    int findFolderRow(const QString &folderKey) const;
    void activateRow(int row);
    void activateCurrent();
    void moveSelection(int delta);
    void updatePanelSize();
    void positionPanel();
    int firstSelectableRow(int start = 0, int step = 1) const;

    QVector<SshProfile> profiles_;
    QStringList recentProfileIds_;
    QStringList groups_;
    QSet<QString> collapsedFolders_;
    QPointer<QWidget> anchor_;
    QFrame *panel_ = nullptr;
    QLineEdit *search_ = nullptr;
    QListWidget *list_ = nullptr;

    Choice choice_ = Choice::None;
    QPixmap backdrop_;
    QString profileId_;
    QVariantAnimation *revealAnimation_ = nullptr;
    qreal revealProgress_ = 1.0;
    bool sized_ = false;
};

} // namespace zerminal
