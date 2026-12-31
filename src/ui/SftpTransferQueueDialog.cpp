#include "ui/SftpTransferQueueDialog.h"

#include "ui/SftpTransferQueueModel.h"

#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QListView>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QVBoxLayout>
#include <QCoreApplication>

namespace zetty {

SftpTransferQueueDialog::SftpTransferQueueDialog(QWidget *parent)
    : QDialog(parent)
{
    setObjectName(QStringLiteral("sftpTransferQueueDialog"));
    setWindowTitle(QCoreApplication::translate("zetty", "传输队列"));
    setModal(false);
    resize(620, 360);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(8);

    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName(QStringLiteral("sftpTransferQueueSummary"));
    summaryLabel_->setTextFormat(Qt::PlainText);
    layout->addWidget(summaryLabel_);

    model_ = new SftpTransferQueueModel(this);
    list_ = new QListView(this);
    list_->setObjectName(QStringLiteral("sftpTransferQueueList"));
    list_->setAlternatingRowColors(true);
    list_->setModel(model_);
    layout->addWidget(list_, 1);

    auto *buttons = new QHBoxLayout;
    buttons->setSpacing(8);
    auto makeButton = [this, buttons](const QString &text, const QString &name) {
        auto *button = new QPushButton(text, this);
        button->setObjectName(name);
        button->setProperty("role", "small");
        button->setFixedHeight(24);
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::PointingHandCursor);
        buttons->addWidget(button);
        return button;
    };
    moveUpButton_ = makeButton(QCoreApplication::translate("zetty", "上移"),
                               QStringLiteral("sftpQueueMoveUpButton"));
    moveDownButton_ = makeButton(QCoreApplication::translate("zetty", "下移"),
                                 QStringLiteral("sftpQueueMoveDownButton"));
    removeButton_ = makeButton(QCoreApplication::translate("zetty", "移除等待项"),
                               QStringLiteral("sftpQueueRemoveButton"));
    retryButton_ = makeButton(QCoreApplication::translate("zetty", "重试失败项"),
                              QStringLiteral("sftpQueueRetryButton"));
    buttons->addStretch(1);
    pauseButton_ = makeButton(QCoreApplication::translate("zetty", "暂停"),
                              QStringLiteral("sftpQueuePauseButton"));
    closeButton_ = makeButton(QCoreApplication::translate("zetty", "关闭"),
                              QStringLiteral("sftpQueueCloseButton"));
    layout->addLayout(buttons);

    connect(list_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this](const QItemSelection &, const QItemSelection &) {
                if (refreshing_)
                    return;
                emit selectionChanged();
            });
    connect(moveUpButton_, &QPushButton::clicked, this, [this]() {
        const quint64 id = selectedTaskId();
        if (id != 0)
            emit moveRequested(id, -1);
    });
    connect(moveDownButton_, &QPushButton::clicked, this, [this]() {
        const quint64 id = selectedTaskId();
        if (id != 0)
            emit moveRequested(id, 1);
    });
    connect(removeButton_, &QPushButton::clicked, this, [this]() {
        const quint64 id = selectedTaskId();
        if (id != 0)
            emit removeRequested(id);
    });
    connect(retryButton_, &QPushButton::clicked, this,
            &SftpTransferQueueDialog::retryFailedRequested);
    connect(pauseButton_, &QPushButton::clicked, this,
            &SftpTransferQueueDialog::pauseToggleRequested);
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::close);
}

quint64 SftpTransferQueueDialog::selectedTaskId() const
{
    if (!list_ || !list_->selectionModel() || !model_)
        return 0;
    const QModelIndexList selected = list_->selectionModel()->selectedIndexes();
    if (selected.isEmpty())
        return 0;
    return model_->taskIdAt(selected.first().row());
}

void SftpTransferQueueDialog::updateSelectionControls(const SftpTransferQueue &queue,
                                                      bool canModify)
{
    const quint64 selectedId = selectedTaskId();
    const int pendingIndex = queue.pendingIndex(selectedId);
    moveUpButton_->setEnabled(canModify && pendingIndex > 0);
    moveDownButton_->setEnabled(canModify && pendingIndex >= 0
                                && pendingIndex + 1 < queue.pendingCount());
    removeButton_->setEnabled(canModify && pendingIndex >= 0);
}

void SftpTransferQueueDialog::refresh(const SftpTransferQueue &queue, bool canModify,
                                      bool paused, int remaining, bool canRetryFailed)
{
    if (!isVisible() || !list_ || !model_)
        return;

    const quint64 selectedId = selectedTaskId();
    const bool hadSelection = list_->selectionModel()
        && !list_->selectionModel()->selectedIndexes().isEmpty();

    QScopedValueRollback<bool> refreshingGuard(refreshing_, true);
    QItemSelectionModel *selection = list_->selectionModel();
    if (selection) {
        model_->setQueue(queue);
        if (hadSelection && selectedId != 0) {
            const int selectedRow = model_->rowForTaskId(selectedId);
            if (selectedRow >= 0) {
                const QModelIndex target = model_->index(selectedRow, 0);
                if (selection->currentIndex() != target
                    || !selection->isSelected(target)) {
                    selection->setCurrentIndex(
                        target,
                        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                }
            } else if (selection->hasSelection() || selection->currentIndex().isValid()) {
                selection->clear();
            }
        } else if (selection->hasSelection() || selection->currentIndex().isValid()) {
            selection->clear();
        }
    } else {
        model_->setQueue(queue);
    }

    int activeCount = 0;
    int pendingCount = 0;
    int successCount = 0;
    int canceledCount = 0;
    if (queue.current())
        ++activeCount;
    pendingCount = queue.pendingCount();
    for (const SftpTransferTask &task : queue.finished()) {
        if (task.state == SftpTransferTask::State::Succeeded)
            ++successCount;
        else if (task.state == SftpTransferTask::State::Canceled)
            ++canceledCount;
    }

    QString text = QCoreApplication::translate("zetty", "传输中 %1 · 等待 %2 · 成功 %3 · 失败 %4")
                       .arg(activeCount)
                       .arg(pendingCount)
                       .arg(successCount)
                       .arg(queue.failedCount());
    if (canceledCount > 0)
        text += QCoreApplication::translate("zetty", " · 已取消 %1").arg(canceledCount);
    summaryLabel_->setText(text);

    updateSelectionControls(queue, canModify);
    pauseButton_->setText(paused ? QCoreApplication::translate("zetty", "继续") : QCoreApplication::translate("zetty", "暂停"));
    pauseButton_->setEnabled(canModify && remaining > 0);
    retryButton_->setText(QCoreApplication::translate("zetty", "重试失败项（%1）").arg(queue.failedCount()));
    retryButton_->setEnabled(canRetryFailed);
}

} // namespace zetty
