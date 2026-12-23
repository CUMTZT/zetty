#pragma once

#include "core/SftpTransferQueue.h"

#include <QDialog>
#include <QtGlobal>

class QLabel;
class QListView;
class QPushButton;

namespace zerminal {

class SftpTransferQueueModel;

/// Non-modal dialog displaying the active, pending, completed and failed SFTP
/// transfers for one panel without exposing internal widget lookups.
class SftpTransferQueueDialog : public QDialog {
    Q_OBJECT

public:
    explicit SftpTransferQueueDialog(QWidget *parent = nullptr);

    void refresh(const SftpTransferQueue &queue, bool canModify, bool paused,
                 int remaining, bool canRetryFailed);
    void updateSelectionControls(const SftpTransferQueue &queue, bool canModify);
    quint64 selectedTaskId() const;

signals:
    void selectionChanged();
    void moveRequested(quint64 id, int delta);
    void removeRequested(quint64 id);
    void retryFailedRequested();
    void pauseToggleRequested();

private:
    QLabel *summaryLabel_ = nullptr;
    QListView *list_ = nullptr;
    SftpTransferQueueModel *model_ = nullptr;
    QPushButton *moveUpButton_ = nullptr;
    QPushButton *moveDownButton_ = nullptr;
    QPushButton *removeButton_ = nullptr;
    QPushButton *retryButton_ = nullptr;
    QPushButton *pauseButton_ = nullptr;
    QPushButton *closeButton_ = nullptr;
    bool refreshing_ = false;
};

} // namespace zerminal
