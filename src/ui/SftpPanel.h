#pragma once

#include "core/SftpClient.h"

#include <QWidget>

class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;
class QHBoxLayout;
class QResizeEvent;

namespace zerminal {

class IconButton;

/// Tabby-inspired SFTP browser shown as a right sidebar inside an SSH pane.
/// It uses the built-in libssh2 transport, so it works for both OpenSSH and
/// built-in SSH profiles while sharing the same host-key/password prompts.
class SftpPanel : public QWidget {
    Q_OBJECT

public:
    explicit SftpPanel(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                       QWidget *parent = nullptr);
    ~SftpPanel() override;

signals:
    void closed();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void buildUi();
    void applyTheme();
    void startConnection();
    void navigate(const QString &path);
    void requestListing(const QString &path);
    void populate(const QString &path, const QVector<SftpEntry> &entries);
    void updateBreadcrumb();
    void applyFilter();
    void setBusy(bool busy);
    void setStatus(const QString &text, bool error = false);
    void showError(const QString &title, const QString &message);
    void downloadItems(const QList<QTreeWidgetItem *> &items);
    void uploadFiles();
    void deleteItem(QTreeWidgetItem *item);
    void createDirectory();
    QString itemRemotePath(const QTreeWidgetItem *item) const;

    SftpClient *client_ = nullptr;
    QWidget *header_ = nullptr;
    QWidget *crumbBar_ = nullptr;
    QHBoxLayout *crumbLayout_ = nullptr;
    QLineEdit *filterEdit_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    IconButton *refreshButton_ = nullptr;
    IconButton *filterButton_ = nullptr;
    IconButton *newDirButton_ = nullptr;
    IconButton *uploadButton_ = nullptr;
    IconButton *downloadButton_ = nullptr;
    IconButton *closeButton_ = nullptr;

    QString initialDirectory_;
    QString homePath_;
    QString currentPath_;
    QString requestedPath_;
    QString previousPath_;
    bool ready_ = false;
    bool busy_ = false;
    bool closedByUser_ = false;
    int transferRemaining_ = 0;
    int transferSucceeded_ = 0;
    QString transferError_;
    bool transfersAreUploads_ = false;
    QString pendingOperation_;
    QString filterText_;
};

} // namespace zerminal
