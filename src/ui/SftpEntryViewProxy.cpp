#include "ui/SftpEntryViewProxy.h"

#include "core/SftpEntryModel.h"
#include "ui/SftpPanelInternal.h"
#include "ui/Theme.h"

namespace zerminal {

SftpEntryViewProxy::SftpEntryViewProxy(QObject *parent)
    : QIdentityProxyModel(parent)
{
    refreshTheme(theme());
}

void SftpEntryViewProxy::refreshTheme(const Theme &t)
{
    folderIcon_ = sftp_panel::iconForEntry(true, false);
    folderLinkIcon_ = sftp_panel::iconForEntry(true, true);
    fileIcon_ = sftp_panel::iconForEntry(false, false);
    fileLinkIcon_ = sftp_panel::iconForEntry(false, true);
    metaFont_ = uiFont(12);
    metaFont_.setFamily(QStringLiteral("JetBrains Mono"));
    mutedBrush_ = QBrush(t.textMuted);

    const int rows = rowCount();
    const int cols = columnCount();
    if (rows > 0 && cols > 0) {
        emit dataChanged(index(0, 0), index(rows - 1, cols - 1),
                         QVector<int>{Qt::DecorationRole, Qt::FontRole,
                                      Qt::ForegroundRole});
    }
}

void SftpEntryViewProxy::setEditableSourceRow(int sourceRow)
{
    if (!sourceModel() || sourceRow < 0 || sourceRow >= sourceModel()->rowCount()) {
        editableIndex_ = QPersistentModelIndex();
        return;
    }
    editableIndex_ =
        sourceModel()->index(sourceRow, SftpEntryModel::NameColumn);
}

int SftpEntryViewProxy::editableSourceRow() const
{
    return editableIndex_.isValid() ? editableIndex_.row() : -1;
}

QVariant SftpEntryViewProxy::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return QVariant();
    if (role == Qt::DecorationRole && index.column() == SftpEntryModel::NameColumn) {
        const bool isDir =
            QIdentityProxyModel::data(index, sftp_entry_model::IsDirectoryRole).toBool();
        const bool isLink =
            QIdentityProxyModel::data(index, sftp_entry_model::IsSymlinkRole).toBool();
        if (isDir)
            return isLink ? folderLinkIcon_ : folderIcon_;
        return isLink ? fileLinkIcon_ : fileIcon_;
    }
    if (index.column() >= SftpEntryModel::SizeColumn
        && index.column() < SftpEntryModel::ColumnCount) {
        if (role == Qt::FontRole)
            return metaFont_;
        if (role == Qt::ForegroundRole)
            return mutedBrush_;
    }
    return QIdentityProxyModel::data(index, role);
}

Qt::ItemFlags SftpEntryViewProxy::flags(const QModelIndex &index) const
{
    Qt::ItemFlags itemFlags = QIdentityProxyModel::flags(index);
    if (index.isValid() && editableIndex_.isValid()
        && index.column() == SftpEntryModel::NameColumn
        && mapToSource(index) == editableIndex_) {
        itemFlags |= Qt::ItemIsEditable;
    }
    return itemFlags;
}

bool SftpEntryViewProxy::setData(const QModelIndex &index, const QVariant &value,
                                 int role)
{
    if (role == Qt::EditRole && index.isValid() && editableIndex_.isValid()
        && index.column() == SftpEntryModel::NameColumn) {
        const QModelIndex sourceIndex = mapToSource(index);
        if (sourceIndex == editableIndex_) {
            emit inlineEditCommitted(sourceIndex.row(), value.toString());
            return true;
        }
    }
    return QIdentityProxyModel::setData(index, value, role);
}

} // namespace zerminal
