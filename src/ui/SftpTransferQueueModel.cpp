#include "ui/SftpTransferQueueModel.h"

#include <QFileInfo>
#include <QSet>
#include <QString>
#include <QVariant>
#include <QCoreApplication>

namespace zetty {

SftpTransferQueueModel::SftpTransferQueueModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

int SftpTransferQueueModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant SftpTransferQueueModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
        return QVariant();
    const Row &row = rows_.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
        return row.text;
    case Qt::ToolTipRole:
        return row.toolTip;
    case TaskIdRole:
        return QVariant::fromValue<qulonglong>(row.id);
    default:
        return QVariant();
    }
}

Qt::ItemFlags SftpTransferQueueModel::flags(const QModelIndex &index) const
{
    if (!index.isValid())
        return Qt::NoItemFlags;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
}

int SftpTransferQueueModel::rowForTaskId(quint64 id) const
{
    if (id == 0)
        return -1;
    for (int row = 0; row < rows_.size(); ++row) {
        if (rows_.at(row).id == id)
            return row;
    }
    return -1;
}

quint64 SftpTransferQueueModel::taskIdAt(int row) const
{
    if (row < 0 || row >= rows_.size())
        return 0;
    return rows_.at(row).id;
}

QVector<SftpTransferQueueModel::Row>
SftpTransferQueueModel::rowsForQueue(const SftpTransferQueue &queue)
{
    QVector<Row> rows;
    QSet<quint64> shownIds;

    auto collectTask = [&rows, &shownIds](const SftpTransferTask &task) {
        if (task.id != 0)
            shownIds.insert(task.id);
        QString stateText;
        switch (task.state) {
        case SftpTransferTask::State::Pending:
            stateText = QCoreApplication::translate("zetty", "等待中");
            break;
        case SftpTransferTask::State::Active:
            stateText = QCoreApplication::translate("zetty", "传输中");
            break;
        case SftpTransferTask::State::Succeeded:
            stateText = QCoreApplication::translate("zetty", "成功");
            break;
        case SftpTransferTask::State::Failed:
            stateText = QCoreApplication::translate("zetty", "失败");
            break;
        case SftpTransferTask::State::Canceled:
            stateText = QCoreApplication::translate("zetty", "已取消");
            break;
        }
        const QString source = task.upload ? task.localPath : task.remotePath;
        const QString target = task.upload ? task.remotePath : task.localPath;
        const QString name = QFileInfo(source).fileName();

        Row row;
        row.id = task.id;
        row.text = QStringLiteral("%1  %2  %3")
                       .arg(stateText,
                            task.upload ? QCoreApplication::translate("zetty", "上传") : QCoreApplication::translate("zetty", "下载"),
                            name.isEmpty() ? target : name);
        row.toolTip = task.upload
            ? QCoreApplication::translate("zetty", "本地：%1\n远端：%2").arg(task.localPath, task.remotePath)
            : QCoreApplication::translate("zetty", "远端：%1\n本地：%2").arg(task.remotePath, task.localPath);
        if (!task.error.isEmpty())
            row.toolTip += QCoreApplication::translate("zetty", "\n错误：%1").arg(task.error);
        rows.append(row);
    };

    if (queue.current())
        collectTask(*queue.current());
    for (const SftpTransferTask &task : queue.pending())
        collectTask(task);
    for (const SftpTransferTask &task : queue.finished())
        collectTask(task);
    for (const SftpTransferTask &task : queue.failed()) {
        if (!shownIds.contains(task.id))
            collectTask(task);
    }
    return rows;
}

void SftpTransferQueueModel::setQueue(const SftpTransferQueue &queue)
{
    const QVector<Row> next = rowsForQueue(queue);

    // Drop rows that left the queue first so the remaining reconciliation can
    // move existing rows upward and insert missing rows at their final index.
    QSet<quint64> nextIds;
    for (const Row &row : next) {
        if (row.id != 0)
            nextIds.insert(row.id);
    }
    for (int row = rows_.size() - 1; row >= 0; --row) {
        const quint64 id = rows_.at(row).id;
        if (id != 0 && nextIds.contains(id))
            continue;
        beginRemoveRows(QModelIndex(), row, row);
        rows_.removeAt(row);
        endRemoveRows();
    }

    int row = 0;
    while (row < next.size()) {
        if (row < rows_.size() && rows_.at(row).id != 0
            && rows_.at(row).id == next.at(row).id) {
            if (!rows_.at(row).sameContent(next.at(row))) {
                rows_[row] = next.at(row);
                emit dataChanged(index(row, 0), index(row, 0),
                                 QVector<int>{Qt::DisplayRole, Qt::ToolTipRole});
            }
            ++row;
            continue;
        }
        int existing = -1;
        if (next.at(row).id != 0) {
            for (int candidate = row + 1; candidate < rows_.size(); ++candidate) {
                if (rows_.at(candidate).id == next.at(row).id) {
                    existing = candidate;
                    break;
                }
            }
        }
        if (existing >= 0) {
            beginMoveRows(QModelIndex(), existing, existing, QModelIndex(), row);
            rows_.move(existing, row);
            endMoveRows();
            if (!rows_.at(row).sameContent(next.at(row))) {
                rows_[row] = next.at(row);
                emit dataChanged(index(row, 0), index(row, 0),
                                 QVector<int>{Qt::DisplayRole, Qt::ToolTipRole});
            }
            ++row;
            continue;
        }
        beginInsertRows(QModelIndex(), row, row);
        rows_.insert(row, next.at(row));
        endInsertRows();
        ++row;
    }

    while (rows_.size() > next.size()) {
        const int last = rows_.size() - 1;
        beginRemoveRows(QModelIndex(), last, last);
        rows_.removeLast();
        endRemoveRows();
    }
}

} // namespace zetty
