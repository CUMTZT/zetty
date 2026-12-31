#include "core/SftpEntryModel.h"

#include "core/SftpEntryFormat.h"

#include <utility>
#include <QCoreApplication>

namespace zetty {

namespace {

using namespace sftp_entry_model;

QString displayTextForColumn(const SftpEntryRow &row, int column)
{
    switch (column) {
    case SftpEntryModel::NameColumn:
        return row.displayName;
    case SftpEntryModel::SizeColumn:
        return row.kind == SftpEntryRow::Kind::Entry && !row.entry.isDirectory
            ? sftpFormatSize(row.entry.size)
            : QString();
    case SftpEntryModel::ModifiedColumn:
        return row.kind == SftpEntryRow::Kind::Entry
            ? sftpFormatDate(row.entry.mtime)
            : QString();
    case SftpEntryModel::ModeColumn:
        return row.kind == SftpEntryRow::Kind::Entry
            ? sftpModeString(row.entry.permissions)
            : QString();
    default:
        return QString();
    }
}

} // namespace

SftpEntryRow SftpEntryRow::parentRow(const QString &displayName)
{
    SftpEntryRow row;
    row.kind = Kind::Parent;
    row.displayName = displayName;
    row.entry.isDirectory = true;
    return row;
}

SftpEntryRow SftpEntryRow::entryRow(const QString &displayName,
                                    const QString &remotePath,
                                    const SftpEntry &entry)
{
    SftpEntryRow row;
    row.kind = Kind::Entry;
    row.displayName = displayName;
    row.remotePath = remotePath;
    row.entry = entry;
    return row;
}

SftpEntryRow SftpEntryRow::placeholderRow(const QString &displayName, bool directory)
{
    SftpEntryRow row;
    row.kind = Kind::Placeholder;
    row.displayName = displayName;
    row.entry.isDirectory = directory;
    return row;
}

SftpEntryModel::SftpEntryModel(QObject *parent)
    : QAbstractTableModel(parent)
{
}

int SftpEntryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : rows_.size();
}

int SftpEntryModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant SftpEntryModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size()
        || index.column() < 0 || index.column() >= ColumnCount) {
        return QVariant();
    }
    const SftpEntryRow &row = rows_.at(index.row());
    const bool isEntry = row.kind == SftpEntryRow::Kind::Entry;
    switch (role) {
    case Qt::DisplayRole:
        return displayTextForColumn(row, index.column());
    case Qt::EditRole:
        return index.column() == NameColumn ? QVariant(row.displayName) : QVariant();
    case Qt::ToolTipRole:
        if (index.column() == NameColumn)
            return row.remotePath.isEmpty() ? row.displayName : row.remotePath;
        return QVariant();
    case Qt::TextAlignmentRole:
        if (index.column() != NameColumn)
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        return QVariant();
    case IsDirectoryRole:
        return row.entry.isDirectory;
    case IsSymlinkRole:
        return row.entry.isSymlink;
    case IsRegularFileRole:
        return row.entry.isRegularFile;
    case IsParentRole:
        return row.kind == SftpEntryRow::Kind::Parent;
    case IsNewEntryRole:
        return row.kind == SftpEntryRow::Kind::Placeholder;
    case EntrySizeRole:
        return isEntry ? QVariant(row.entry.size) : QVariant(qulonglong(0));
    case EntryMtimeRole:
        return isEntry ? QVariant(row.entry.mtime) : QVariant(0u);
    case EntryModeRole:
        return isEntry ? QVariant(row.entry.permissions) : QVariant(0u);
    case RemotePathRole:
        return row.remotePath;
    case DisplayNameRole:
        return row.displayName;
    default:
        return QVariant();
    }
}

QVariant SftpEntryModel::headerData(int section, Qt::Orientation orientation,
                                    int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return QAbstractTableModel::headerData(section, orientation, role);
    switch (section) {
    case NameColumn:
        return QCoreApplication::translate("zetty", "名称");
    case SizeColumn:
        return QCoreApplication::translate("zetty", "大小");
    case ModifiedColumn:
        return QCoreApplication::translate("zetty", "修改时间");
    case ModeColumn:
        return QCoreApplication::translate("zetty", "权限");
    default:
        return QVariant();
    }
}

Qt::ItemFlags SftpEntryModel::flags(const QModelIndex &index) const
{
    if (!index.isValid())
        return Qt::NoItemFlags;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
}

void SftpEntryModel::clear()
{
    if (rows_.isEmpty()) {
        rowIndexByRemotePath_.clear();
        rowCountByRemotePath_.clear();
        return;
    }
    beginResetModel();
    rows_.clear();
    rowIndexByRemotePath_.clear();
    rowCountByRemotePath_.clear();
    endResetModel();
}

void SftpEntryModel::setRows(QVector<SftpEntryRow> rows)
{
    beginResetModel();
    rows_ = std::move(rows);
    rebuildRemotePathIndex();
    endResetModel();
}

void SftpEntryModel::appendEntryRow(const SftpEntryRow &entryRow)
{
    insertEntryRow(rows_.size(), entryRow);
}

void SftpEntryModel::appendEntryRows(const QVector<SftpEntryRow> &entryRows)
{
    if (entryRows.isEmpty())
        return;
    const int first = rows_.size();
    const int last = first + entryRows.size() - 1;
    beginInsertRows(QModelIndex(), first, last);
    rows_.reserve(rows_.size() + entryRows.size());
    for (int i = 0; i < entryRows.size(); ++i) {
        const SftpEntryRow &entryRow = entryRows.at(i);
        const int row = first + i;
        rows_.append(entryRow);
        if (!entryRow.remotePath.isEmpty()) {
            const int previousCount =
                rowCountByRemotePath_.value(entryRow.remotePath, 0);
            rowCountByRemotePath_.insert(entryRow.remotePath, previousCount + 1);
            if (previousCount == 0)
                rowIndexByRemotePath_.insert(entryRow.remotePath, row);
        }
    }
    endInsertRows();
}

void SftpEntryModel::insertEntryRow(int row, const SftpEntryRow &entryRow)
{
    if (row < 0 || row > rows_.size())
        return;
    beginInsertRows(QModelIndex(), row, row);
    if (row < rows_.size()) {
        for (auto it = rowIndexByRemotePath_.begin();
             it != rowIndexByRemotePath_.end(); ++it) {
            if (it.value() >= row)
                ++it.value();
        }
    }
    rows_.insert(row, entryRow);
    if (!entryRow.remotePath.isEmpty()) {
        const int previousCount =
            rowCountByRemotePath_.value(entryRow.remotePath, 0);
        rowCountByRemotePath_.insert(entryRow.remotePath, previousCount + 1);
        if (previousCount == 0) {
            rowIndexByRemotePath_.insert(entryRow.remotePath, row);
        } else {
            auto it = rowIndexByRemotePath_.find(entryRow.remotePath);
            if (it != rowIndexByRemotePath_.end() && it.value() > row)
                it.value() = row;
        }
    }
    endInsertRows();
}

bool SftpEntryModel::removeEntryRow(int row)
{
    if (row < 0 || row >= rows_.size())
        return false;
    const QString removedPath = rows_.at(row).remotePath;
    beginRemoveRows(QModelIndex(), row, row);
    rows_.removeAt(row);
    if (row < rows_.size()) {
        for (auto it = rowIndexByRemotePath_.begin();
             it != rowIndexByRemotePath_.end(); ++it) {
            if (it.value() > row)
                --it.value();
        }
    }
    if (!removedPath.isEmpty()) {
        auto countIt = rowCountByRemotePath_.find(removedPath);
        if (countIt != rowCountByRemotePath_.end()) {
            --countIt.value();
            if (countIt.value() <= 0) {
                rowCountByRemotePath_.erase(countIt);
                rowIndexByRemotePath_.remove(removedPath);
            } else {
                auto indexIt = rowIndexByRemotePath_.find(removedPath);
                if (indexIt != rowIndexByRemotePath_.end()
                    && indexIt.value() == row) {
                    for (int next = row; next < rows_.size(); ++next) {
                        if (rows_.at(next).remotePath == removedPath) {
                            indexIt.value() = next;
                            break;
                        }
                    }
                }
            }
        }
    }
    endRemoveRows();
    return true;
}

bool SftpEntryModel::updateEntry(const QString &remotePath, const SftpEntry &entry)
{
    const int row = rowForRemotePath(remotePath);
    if (row < 0)
        return false;
    rows_[row].entry = entry;
    emit dataChanged(index(row, NameColumn), index(row, ColumnCount - 1),
                     QVector<int>{Qt::DisplayRole, IsDirectoryRole,
                                  IsSymlinkRole, IsRegularFileRole,
                                  EntrySizeRole, EntryMtimeRole,
                                  EntryModeRole});
    return true;
}

bool SftpEntryModel::setDisplayName(int row, const QString &displayName)
{
    if (row < 0 || row >= rows_.size())
        return false;
    if (rows_.at(row).displayName == displayName)
        return true;
    rows_[row].displayName = displayName;
    const QModelIndex nameIndex = index(row, NameColumn);
    emit dataChanged(nameIndex, nameIndex,
                     QVector<int>{Qt::DisplayRole, Qt::ToolTipRole,
                                  DisplayNameRole});
    return true;
}

int SftpEntryModel::findNewEntryRow() const
{
    for (int row = 0; row < rows_.size(); ++row) {
        if (rows_.at(row).kind == SftpEntryRow::Kind::Placeholder)
            return row;
    }
    return -1;
}

int SftpEntryModel::rowForRemotePath(const QString &remotePath) const
{
    if (remotePath.isEmpty())
        return -1;
    const auto it = rowIndexByRemotePath_.constFind(remotePath);
    return it == rowIndexByRemotePath_.constEnd() ? -1 : it.value();
}

void SftpEntryModel::rebuildRemotePathIndex()
{
    rowIndexByRemotePath_.clear();
    rowCountByRemotePath_.clear();
    rowIndexByRemotePath_.reserve(rows_.size());
    rowCountByRemotePath_.reserve(rows_.size());
    for (int row = 0; row < rows_.size(); ++row) {
        const QString &remotePath = rows_.at(row).remotePath;
        if (remotePath.isEmpty())
            continue;
        const int count = ++rowCountByRemotePath_[remotePath];
        if (count == 1)
            rowIndexByRemotePath_.insert(remotePath, row);
    }
}

QModelIndex SftpEntryModel::indexForRemotePath(const QString &remotePath,
                                               int column) const
{
    const int row = rowForRemotePath(remotePath);
    if (row < 0 || column < 0 || column >= ColumnCount)
        return QModelIndex();
    return index(row, column);
}

const SftpEntryRow &SftpEntryModel::rowAt(int row) const
{
    Q_ASSERT(row >= 0 && row < rows_.size());
    return rows_.at(row);
}

SftpSortFilterProxyModel::SftpSortFilterProxyModel(QObject *parent)
    : QSortFilterProxyModel(parent)
{
    setDynamicSortFilter(true);
}

void SftpSortFilterProxyModel::setFilterText(const QString &text)
{
    const QString normalized = text.trimmed();
    if (filterText_ == normalized)
        return;
    filterText_ = normalized;
    invalidateFilter();
}

void SftpSortFilterProxyModel::setSortPreferences(SftpSortField field,
                                                  bool ascending,
                                                  bool directoriesFirst)
{
    sortField_ = field;
    ascending_ = ascending;
    directoriesFirst_ = directoriesFirst;
    applySort();
}

void SftpSortFilterProxyModel::setShowParentRow(bool show)
{
    if (showParentRow_ == show)
        return;
    showParentRow_ = show;
    invalidateFilter();
}

void SftpSortFilterProxyModel::sort(int column, Qt::SortOrder order)
{
    SftpSortField field;
    switch (column) {
    case SftpEntryModel::NameColumn:
        field = SftpSortField::Name;
        break;
    case SftpEntryModel::SizeColumn:
        field = SftpSortField::Size;
        break;
    case SftpEntryModel::ModifiedColumn:
        field = SftpSortField::Modified;
        break;
    default:
        // Permissions have no persisted sort mode; ignore header sorting
        // instead of silently reordering by name.
        return;
    }
    setSortPreferences(field, order == Qt::AscendingOrder, directoriesFirst_);
}

void SftpSortFilterProxyModel::applySort()
{
    int column = SftpEntryModel::NameColumn;
    switch (sortField_) {
    case SftpSortField::Size:
        column = SftpEntryModel::SizeColumn;
        break;
    case SftpSortField::Modified:
        column = SftpEntryModel::ModifiedColumn;
        break;
    case SftpSortField::Name:
    default:
        column = SftpEntryModel::NameColumn;
        break;
    }
    const Qt::SortOrder order =
        ascending_ ? Qt::AscendingOrder : Qt::DescendingOrder;
    if (sortColumn() == column && sortOrder() == order) {
        invalidate();
    } else {
        QSortFilterProxyModel::sort(column, order);
    }
}

bool SftpSortFilterProxyModel::filterAcceptsRow(
    int sourceRow, const QModelIndex &sourceParent) const
{
    Q_UNUSED(sourceParent);
    const auto *model = qobject_cast<const SftpEntryModel *>(sourceModel());
    if (!model || sourceRow < 0 || sourceRow >= model->rowCount())
        return false;
    const SftpEntryRow &row = model->rowAt(sourceRow);
    if (row.kind == SftpEntryRow::Kind::Parent)
        return showParentRow_ && filterText_.isEmpty();
    if (filterText_.isEmpty())
        return true;
    if (row.kind == SftpEntryRow::Kind::Placeholder)
        return true;
    return row.displayName.contains(filterText_, Qt::CaseInsensitive);
}

bool SftpSortFilterProxyModel::lessThan(const QModelIndex &left,
                                        const QModelIndex &right) const
{
    const auto *model = qobject_cast<const SftpEntryModel *>(sourceModel());
    if (!model || !left.isValid() || !right.isValid())
        return QSortFilterProxyModel::lessThan(left, right);
    const SftpEntryRow &a = model->rowAt(left.row());
    const SftpEntryRow &b = model->rowAt(right.row());

    // QSortFilterProxyModel reverses the comparator arguments for descending
    // order.  Keep the structural priorities (parent, placeholder, directories)
    // independent of that reversal so they stay at the top in both directions.
    const bool ascending = sortOrder() == Qt::AscendingOrder;
    auto rankFor = [this](const SftpEntryRow &row) {
        switch (row.kind) {
        case SftpEntryRow::Kind::Parent:
            return 0;
        case SftpEntryRow::Kind::Placeholder:
            return 1;
        case SftpEntryRow::Kind::Entry:
        default:
            if (directoriesFirst_)
                return row.entry.isDirectory ? 2 : 3;
            return 2;
        }
    };
    const int rankA = rankFor(a);
    const int rankB = rankFor(b);
    if (rankA != rankB)
        return ascending ? rankA < rankB : rankA > rankB;

    int order = 0;
    switch (sortField_) {
    case SftpSortField::Size:
        order = a.entry.size < b.entry.size
            ? -1
            : (a.entry.size > b.entry.size ? 1 : 0);
        break;
    case SftpSortField::Modified:
        order = a.entry.mtime < b.entry.mtime
            ? -1
            : (a.entry.mtime > b.entry.mtime ? 1 : 0);
        break;
    case SftpSortField::Name:
    default:
        order = a.displayName.compare(b.displayName, Qt::CaseInsensitive);
        break;
    }
    if (order == 0)
        order = a.displayName.compare(b.displayName, Qt::CaseInsensitive);
    if (order == 0)
        order = a.displayName.compare(b.displayName, Qt::CaseSensitive);
    if (order == 0)
        order = a.remotePath.compare(b.remotePath, Qt::CaseSensitive);
    return order < 0;
}

} // namespace zetty
