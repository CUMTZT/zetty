#pragma once

#include "core/Models.h"

#include <QSet>
#include <QString>
#include <QWidget>

class QEvent;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QTreeWidget;
class QTreeWidgetItem;

namespace zerminal {

class ConfigRepository;
class IconButton;

/// Collapsible left sidebar listing SSH hosts grouped by their multi-level
/// folder paths, with search, recent connections, context actions and fixed
/// quick actions at the bottom.
class HostTreeSidebar : public QWidget {
    Q_OBJECT

public:
    explicit HostTreeSidebar(ConfigRepository *repository,
                             QWidget *parent = nullptr);

    void rebuild();
    void focusSearch();
    void clearSearch();
    QString searchText() const;
    QTreeWidget *treeWidget() const { return tree_; }
    QLineEdit *searchEdit() const { return search_; }

signals:
    void closeRequested();
    void profileActivated(const QString &profileId);
    void profileProxyRequested(const QString &profileId);
    void editProfileRequested(const QString &profileId);
    void duplicateProfileRequested(const QString &profileId);
    void deleteProfileRequested(const QString &profileId);
    void createProfileRequested(const QString &groupPath);
    void renameGroupRequested(const QString &groupPath);
    void quickConnectRequested();
    void tunnelManagerRequested();
    void manageHostsRequested();
    void collapsedGroupsChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void buildUi();
    void applyTheme();
    void updateTreeIcons();
    void updateItemIcon(QTreeWidgetItem *item);
    void showContextMenu(const QPoint &pos);
    void activateItem(QTreeWidgetItem *item);
    void toggleFolderItem(QTreeWidgetItem *item);
    void updateEmptyState();
    QString profileDescription(const SshProfile &profile) const;
    bool profileMatches(const SshProfile &profile, const QString &needle) const;

    ConfigRepository *repository_ = nullptr;
    QLineEdit *search_ = nullptr;
    IconButton *newButton_ = nullptr;
    IconButton *closeButton_ = nullptr;
    QStackedWidget *contentStack_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QWidget *emptyPage_ = nullptr;
    QLabel *emptyTitle_ = nullptr;
    QLabel *emptyHint_ = nullptr;
    QPushButton *emptyNewButton_ = nullptr;
    QPushButton *emptyQuickButton_ = nullptr;
    QWidget *footer_ = nullptr;
    QPushButton *quickConnectButton_ = nullptr;
    QPushButton *newHostButton_ = nullptr;
    QPushButton *tunnelButton_ = nullptr;
    QPushButton *manageButton_ = nullptr;
    QSet<QString> collapsedGroups_;
    bool rebuilding_ = false;
};

} // namespace zerminal
