#pragma once

#include "core/Models.h"
#include "core/SftpTypes.h"

#include <QAbstractTableModel>
#include <QHash>
#include <QSortFilterProxyModel>
#include <QString>
#include <QVector>
#include <Qt>
#include <QCoreApplication>

namespace zetty {

namespace sftp_entry_model {

enum Role {
    IsDirectoryRole = Qt::UserRole + 1,
    IsSymlinkRole,
    IsRegularFileRole,
    IsParentRole,
    IsNewEntryRole,
    EntrySizeRole,
    EntryMtimeRole,
    EntryModeRole,
    RemotePathRole,
    DisplayNameRole,
};

} // namespace sftp_entry_model

/// One row in the SFTP entry model.  Rows keep the complete remote directory
/// listing instead of only the currently rendered page so selection, filtering
/// and path lookups are never limited by a UI page size.
struct SftpEntryRow {
    enum class Kind {
        Parent,
        Entry,
        Placeholder,
    };

    Kind kind = Kind::Entry;
    QString displayName;
    QString remotePath;
    SftpEntry entry;

    static SftpEntryRow parentRow(const QString &displayName = QCoreApplication::translate("zetty", "上一级"));
    static SftpEntryRow entryRow(const QString &displayName, const QString &remotePath,
                                 const SftpEntry &entry);
    static SftpEntryRow placeholderRow(const QString &displayName, bool directory);
};

/// Pure QtCore table model for SFTP directory listings and search results.
/// Decorations and theme fonts stay in the view/delegate layer.
class SftpEntryModel : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column {
        NameColumn = 0,
        SizeColumn = 1,
        ModifiedColumn = 2,
        ModeColumn = 3,
        ColumnCount = 4,
    };

    explicit SftpEntryModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;

    void clear();
    void setRows(QVector<SftpEntryRow> rows);
    void appendEntryRow(const SftpEntryRow &entryRow);
    void appendEntryRows(const QVector<SftpEntryRow> &entryRows);
    void insertEntryRow(int row, const SftpEntryRow &entryRow);
    bool removeEntryRow(int row);
    bool updateEntry(const QString &remotePath, const SftpEntry &entry);
    bool setDisplayName(int row, const QString &displayName);

    int findNewEntryRow() const;
    int rowForRemotePath(const QString &remotePath) const;
    QModelIndex indexForRemotePath(const QString &remotePath,
                                   int column = NameColumn) const;
    const SftpEntryRow &rowAt(int row) const;
    const QVector<SftpEntryRow> &rows() const { return rows_; }

private:
    void rebuildRemotePathIndex();

    QVector<SftpEntryRow> rows_;
    QHash<QString, int> rowIndexByRemotePath_;
    QHash<QString, int> rowCountByRemotePath_;
};

/// Filtering and sorting proxy for SftpEntryModel.  Directory-first ordering
/// is preserved for both ascending and descending sorts, matching the panel's
/// existing sort preferences.
class SftpSortFilterProxyModel : public QSortFilterProxyModel {
    Q_OBJECT

public:
    explicit SftpSortFilterProxyModel(QObject *parent = nullptr);

    void setFilterText(const QString &text);
    const QString &filterText() const { return filterText_; }
    void setSortPreferences(SftpSortField field, bool ascending,
                            bool directoriesFirst);
    void setShowParentRow(bool show);
    bool showParentRow() const { return showParentRow_; }

    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

protected:
    bool filterAcceptsRow(int sourceRow,
                          const QModelIndex &sourceParent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    void applySort();

    SftpSortField sortField_ = SftpSortField::Name;
    bool ascending_ = true;
    bool directoriesFirst_ = true;
    bool showParentRow_ = true;
    QString filterText_;
};

} // namespace zetty
