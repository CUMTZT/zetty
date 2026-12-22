#include "ui/SftpTransferQueueDialog.h"

#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QVariant>

namespace zerminal {

SftpTransferQueueDialog::SftpTransferQueueDialog(QWidget *parent)
    : QDialog(parent)
{
    setObjectName(QStringLiteral("sftpTransferQueueDialog"));
    setWindowTitle(QStringLiteral("传输队列"));
    setModal(false);
    resize(620, 360);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(8);

    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName(QStringLiteral("sftpTransferQueueSummary"));
    summaryLabel_->setTextFormat(Qt::PlainText);
    layout->addWidget(summaryLabel_);

    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("sftpTransferQueueList"));
    list_->setAlternatingRowColors(true);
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
    moveUpButton_ = makeButton(QStringLiteral("上移"),
                               QStringLiteral("sftpQueueMoveUpButton"));
    moveDownButton_ = makeButton(QStringLiteral("下移"),
                                 QStringLiteral("sftpQueueMoveDownButton"));
    removeButton_ = makeButton(QStringLiteral("移除等待项"),
                               QStringLiteral("sftpQueueRemoveButton"));
    retryButton_ = makeButton(QStringLiteral("重试失败项"),
                              QStringLiteral("sftpQueueRetryButton"));
    buttons->addStretch(1);
    pauseButton_ = makeButton(QStringLiteral("暂停"),
                              QStringLiteral("sftpQueuePauseButton"));
    closeButton_ = makeButton(QStringLiteral("关闭"),
                              QStringLiteral("sftpQueueCloseButton"));
    layout->addLayout(buttons);

    connect(list_, &QListWidget::itemSelectionChanged, this,
            &SftpTransferQueueDialog::selectionChanged);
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
    if (!list_)
        return 0;
    const QList<QListWidgetItem *> selected = list_->selectedItems();
    if (selected.isEmpty())
        return 0;
    return selected.first()->data(Qt::UserRole).toULongLong();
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
    if (!isVisible() || !list_)
        return;
    const quint64 selectedId = selectedTaskId();
    QSignalBlocker blocker(list_);
    list_->clear();
    QSet<quint64> shownIds;
    int activeCount = 0;
    int pendingCount = 0;
    int successCount = 0;
    int canceledCount = 0;

    auto addTask = [this, selectedId, &shownIds](const SftpTransferTask &task) {
        if (task.id != 0)
            shownIds.insert(task.id);
        QString stateText;
        switch (task.state) {
        case SftpTransferTask::State::Pending:
            stateText = QStringLiteral("等待中");
            break;
        case SftpTransferTask::State::Active:
            stateText = QStringLiteral("传输中");
            break;
        case SftpTransferTask::State::Succeeded:
            stateText = QStringLiteral("成功");
            break;
        case SftpTransferTask::State::Failed:
            stateText = QStringLiteral("失败");
            break;
        case SftpTransferTask::State::Canceled:
            stateText = QStringLiteral("已取消");
            break;
        }
        const QString source = task.upload ? task.localPath : task.remotePath;
        const QString target = task.upload ? task.remotePath : task.localPath;
        const QString name = QFileInfo(source).fileName();
        auto *item = new QListWidgetItem(
            QStringLiteral("%1  %2  %3")
                .arg(stateText,
                     task.upload ? QStringLiteral("上传") : QStringLiteral("下载"),
                     name.isEmpty() ? target : name),
            list_);
        item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(task.id));
        QString tip = task.upload
            ? QStringLiteral("本地：%1\n远端：%2").arg(task.localPath, task.remotePath)
            : QStringLiteral("远端：%1\n本地：%2").arg(task.remotePath, task.localPath);
        if (!task.error.isEmpty())
            tip += QStringLiteral("\n错误：%1").arg(task.error);
        item->setToolTip(tip);
        if (task.id == selectedId)
            list_->setCurrentItem(item);
    };

    if (queue.current()) {
        ++activeCount;
        addTask(*queue.current());
    }
    for (const SftpTransferTask &task : queue.pending()) {
        ++pendingCount;
        addTask(task);
    }
    for (const SftpTransferTask &task : queue.finished()) {
        if (task.state == SftpTransferTask::State::Succeeded)
            ++successCount;
        else if (task.state == SftpTransferTask::State::Canceled)
            ++canceledCount;
        addTask(task);
    }
    for (const SftpTransferTask &task : queue.failed()) {
        if (!shownIds.contains(task.id))
            addTask(task);
    }

    QString text = QStringLiteral("传输中 %1 · 等待 %2 · 成功 %3 · 失败 %4")
                       .arg(activeCount)
                       .arg(pendingCount)
                       .arg(successCount)
                       .arg(queue.failedCount());
    if (canceledCount > 0)
        text += QStringLiteral(" · 已取消 %1").arg(canceledCount);
    summaryLabel_->setText(text);

    updateSelectionControls(queue, canModify);
    pauseButton_->setText(paused ? QStringLiteral("继续") : QStringLiteral("暂停"));
    pauseButton_->setEnabled(canModify && remaining > 0);
    retryButton_->setText(QStringLiteral("重试失败项（%1）").arg(queue.failedCount()));
    retryButton_->setEnabled(canRetryFailed);
}

} // namespace zerminal
