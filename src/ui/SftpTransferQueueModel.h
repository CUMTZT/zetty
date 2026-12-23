#pragma once

#include "core/SftpTransferQueue.h"

#include <QAbstractListModel>
#include <QVector>
#include <QtGlobal>

namespace zerminal {

/// List model for one SFTP panel's transfer queue.  Updates are reconciled by
/// task id and reported with fine-grained insert/remove/move/dataChanged
/// signals so the view never rebuilds all rows on progress updates.
class SftpTransferQueueModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        TaskIdRole = Qt::UserRole + 1,
    };

    explicit SftpTransferQueueModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index,
                  int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;

    void setQueue(const SftpTransferQueue &queue);
    int rowForTaskId(quint64 id) const;
    quint64 taskIdAt(int row) const;

private:
    struct Row {
        quint64 id = 0;
        QString text;
        QString toolTip;

        bool sameContent(const Row &other) const
        {
            return id == other.id && text == other.text && toolTip == other.toolTip;
        }
    };

    static QVector<Row> rowsForQueue(const SftpTransferQueue &queue);

    QVector<Row> rows_;
};

} // namespace zerminal
