#pragma once

#include <QBrush>
#include <QFont>
#include <QIcon>
#include <QIdentityProxyModel>
#include <QPersistentModelIndex>

namespace zerminal {

struct Theme;

/// UI presentation layer over SftpEntryModel: caches theme icons, monospace
/// metadata styling, and exposes inline editing for a single source row.
class SftpEntryViewProxy : public QIdentityProxyModel {
    Q_OBJECT

public:
    explicit SftpEntryViewProxy(QObject *parent = nullptr);

    void refreshTheme(const Theme &theme);
    void setEditableSourceRow(int sourceRow);
    int editableSourceRow() const;

    QVariant data(const QModelIndex &index,
                  int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    bool setData(const QModelIndex &index, const QVariant &value,
                 int role = Qt::EditRole) override;

signals:
    void inlineEditCommitted(int sourceRow, const QString &text);

private:
    QIcon folderIcon_;
    QIcon folderLinkIcon_;
    QIcon fileIcon_;
    QIcon fileLinkIcon_;
    QFont metaFont_;
    QBrush mutedBrush_;
    QPersistentModelIndex editableIndex_;
};

} // namespace zerminal
