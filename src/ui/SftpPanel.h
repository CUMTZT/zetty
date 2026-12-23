#pragma once

#include "core/LocalUploadPlanner.h"
#include "core/SftpClient.h"
#include "core/SftpCopyJob.h"
#include "core/SftpDeleteScan.h"
#include "core/SftpDirectoryDownloadScan.h"
#include "core/SftpSearchEngine.h"
#include "core/SftpTransferQueue.h"

#include <QFutureWatcher>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QWidget>

#include <atomic>
#include <memory>
#include <optional>

class QAction;
class QDialog;
class QLabel;
class QLineEdit;
class QMenu;
class QProgressBar;
class QPushButton;
class QShortcut;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;
class QHBoxLayout;
class QResizeEvent;
class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class QTemporaryDir;

namespace zerminal {

class IconButton;
class SftpEditManager;
class SftpTransferQueueDialog;

/// Remote file browser for both SFTP backends, embedded beside the terminal.
class SftpPanel : public QWidget {
    Q_OBJECT

public:
    explicit SftpPanel(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                       QWidget *parent = nullptr);
    SftpPanel(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
              const SftpSearchLimits &searchLimits, QWidget *parent = nullptr);
    ~SftpPanel() override;

    /// Stops any in-flight connection/transfer immediately.  The panel may
    /// still be alive while deleteLater() is pending, so this must not wait
    /// for the destructor.
    void shutdown();
    bool isShuttingDown() const { return shutdownRequested_; }
    bool hasPendingEdits() const;
    int pendingEditCount() const;
    /// Queues local file or directory uploads to a remote directory.  An empty
    /// directory resolves to the SFTP home once the connection is ready.
    void uploadLocalFilesToDirectory(const QStringList &paths, const QString &directory);
    /// Recursively downloads a remote directory into a new local directory.
    /// The local target must not exist; symlinks and special entries are skipped.
    void downloadDirectoryTo(const QString &remotePath, const QString &localPath);
    /// Recursively uploads a local directory into the current remote directory.
    void uploadLocalDirectoryTo(const QString &localDirectory,
                                const QString &remoteDirectory);
    /// Applies the persisted SFTP preferences without emitting settingsChanged.
    void applySftpSettings(const SftpSettings &settings);
    /// Current remote directory shown by the sidebar.
    QString remoteDirectory() const { return currentPath_; }
    /// True when `spec` still targets the endpoint this panel is attached to.
    bool canReuseEndpoint(const SftpLaunchSpec &spec) const;
    /// Updates the endpoint snapshot used for automatic reconnects.
    void updateLaunchSpec(const SftpLaunchSpec &spec);
    /// Navigates the sidebar to `remoteDirectory` without recreating the SFTP
    /// session.  No-op when empty or when already displaying that directory.
    void openRemoteDirectory(const QString &remoteDirectory);
    void setReconnectPolicy(bool enabled, int maxAttempts, int intervalMs);

signals:
    void closed();
    void settingsChanged(const SftpSettings &settings);
    void switchTerminalDirectoryRequested(const QString &remoteDirectory);
    void openTerminalRequested(const QString &remoteDirectory);
    void transferQueueChanged();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct EntrySelection {
        QString name;
        QString remotePath;
        qint64 size = 0;
        bool directory = false;
        bool isSymlink = false;
        quint32 permissions = 0;
        quint32 mtime = 0;
        bool isRegularFile = false;
    };

    using SearchHit = SftpSearchHit;

    struct PendingUpload {
        QStringList files;
        QStringList directories;
        QString directory;
    };

    using TransferTask = SftpTransferTask;

    using SearchMode = SftpSearchMode;

    enum class SortColumn {
        Name,
        Size,
        Modified,
    };

    void buildUi(const QString &host);
    void applyTheme();
    void startConnection();
    void navigate(const QString &path);
    void activateItem(QTreeWidgetItem *item);
    QTreeWidgetItem *findItemForRemotePath(const QString &remotePath);
    void populate(const QString &path,
                  const std::shared_ptr<const QVector<SftpEntry>> &entries,
                  bool holdBusy = false);
    void applyDisplayResult(const QString &path, QVector<SftpEntry> entries);
    void renderNextPage();
    void renderAllEntries();
    void updateLoadMoreButton();
    void cancelDisplayRefresh();
    void handleConnectionLost(const QString &message);
    void handleReconnectScheduled(int attempt, int maxAttempts, int delayMs,
                                  const QString &reason);
    void handleConnectionRecovered(const QString &homePath);
    void manualReconnect();
    bool hasActiveWork() const;
    void captureCurrentViewState(const QString &path);
    void restorePendingViewState();
    void collectCurrentRemoteEntryNames(QSet<QString> *files,
                                        QSet<QString> *directories) const;
    bool currentDirectoryHasEntry(const QString &name,
                                  const QString &exceptName = QString()) const;
    void navigateHistory(int delta);
    void clearPendingViewState();
    QTreeWidgetItem *addEntryItem(const QString &displayName, const SftpEntry &entry,
                                  const QString &remotePath);
    void appendSortMenu(QMenu *menu);
    void setSort(SortColumn column, bool ascending);
    void setDirectoriesFirst(bool enabled);
    void applySort();
    SftpSettings currentSettings() const;
    bool searchHitLess(const SearchHit &a, const SearchHit &b) const;
    void updateBreadcrumb();
    void showBookmarkMenu();
    void toggleCurrentDirectoryBookmark();
    void openAdvancedSearch();
    void startSearch(const QString &pattern, SearchMode mode, bool recursive);
    void requestNextSearchDirectory();
    void handleSearchDirectoryListed(const QString &path, const QVector<SftpEntry> &entries,
                                     const QString &error);
    void finishSearch();
    void resetSearchState();
    void leaveSearchResults();
    void cancelSearch();
    void stopOrLeaveSearch();
    void updateSearchSummary();
    void setBusy(bool busy);
    void setStatus(const QString &text, bool error = false);
    void showError(const QString &title, const QString &message);
    void downloadItems(QList<EntrySelection> entries);
    QList<EntrySelection> selectedEntries() const;
    void copyEntries(const QList<EntrySelection> &entries);
    void copyRemotePaths(const QStringList &paths);
    void copySelectedEntries();
    void pasteClipboard();
    void downloadDirectory(const EntrySelection &entry);
    void requestNextDirectoryDownload();
    void handleDirectoryDownloadListing(const QString &path,
                                        const QVector<SftpEntry> &entries,
                                        const QString &error);
    void finishDirectoryDownloadScan();
    void abortDirectoryDownload(const QString &error);
    void clearDirectoryDownloadScan();
    void uploadDirectory();
    void startUploadDirectoryNext();
    void startUploadDirectoryFiles();
    void clearUploadDirectoryState();
    struct UploadScanResult {
        bool ok = false;
        bool canceled = false;
        LocalUploadPlanner::Plan plan;
        QString error;
        QString errorTitle;
    };
    void uploadFiles();
    void beginUploadScan(const QStringList &directories, const QStringList &files,
                         const QString &targetDirectory,
                         const QSet<QString> &overwriteNames,
                         const QString &uploadStatus);
    void cancelUploadScan();
    void startLocalFileUploads(const QStringList &files);
    void startLocalUploads(const QStringList &files, const QStringList &directories);
    void maybeStartPendingUpload();
    QString pendingUploadTarget(const PendingUpload &pending) const;
    int pendingUploadItemCount() const;
    void removePendingUploadsForTarget(const QString &target, int *batches, int *items);
    bool canAcceptLocalFileDrop() const;
    void deleteItems(QList<EntrySelection> entries);
    void startDeleteScan(const QList<EntrySelection> &entries);
    void requestNextDeleteScanDirectory();
    void handleDeleteDirectoryListing(const QString &path,
                                      const QVector<SftpEntry> &entries,
                                      const QString &error);
    void finishDeleteScan();
    void clearDeleteScanState();
    bool confirmDeleteEntries(const QList<EntrySelection> &entries,
                              int nonEmptyDirectories);
    void beginDeletePlan(const QStringList &files, QStringList directories,
                         int selectedCount, bool showProgress);
    void finishDeleteBatch();
    void renameItem(EntrySelection entry);
    void changePermissions(const QList<EntrySelection> &entries);
    void finishPermissionBatch();
    void cancelActiveTransfers();
    void submitTransferBatch(const QVector<TransferTask> &tasks, const QString &status,
                             bool clearFailed);
    void startNextTransferTask();
    void finishTransferBatch(bool canceled);
    void appendFinishedTransfer(const TransferTask &task);
    void setTransferPaused(bool paused);
    void updateTransferControls();
    void showTransferQueueDialog();
    void refreshTransferQueueDialog();
    void updateTransferQueueSelectionControls();
    void movePendingTransfer(quint64 id, int delta);
    void removePendingTransfer(quint64 id);
    void updateRetryFailedButton();
    void retryFailedTransfers(const QVector<TransferTask> &tasks);
    void showFailedTransfersMenu();
    void startCopyJob(const QVector<SftpCopyJob::Source> &sources, int skipped);
    void requestUserClose();
    bool confirmCloseWithPendingEdits();
    void beginInlineEdit(QTreeWidgetItem *item);
    void commitInlineRename(QTreeWidgetItem *item, int column);
    void removeNewEntryPlaceholder();
    void createDirectory();
    void createFile();
    void startNewFileUpload(const QString &remotePath, const QString &fileName);
    void beginPathEdit(bool moving = false, const QString &sourcePath = QString(),
                       bool sourceIsDirectory = false);
    void finishPathEdit();
    void commitPathEdit();
    EntrySelection entrySelection(const QTreeWidgetItem &item) const;
    bool canOperate() const { return ready_ && !busy_ && !closedByUser_; }
    bool canOpenTerminal() const
    {
        return canOperate() && isValidSessionRemoteDirectory(currentPath_);
    }
    bool canBookmarkCurrent() const
    {
        return canOperate() && isValidSessionRemoteDirectory(currentPath_);
    }

    SftpClient *client_ = nullptr;
    SftpLaunchSpec spec_;
    QWidget *header_ = nullptr;
    QWidget *crumbBar_ = nullptr;
    QHBoxLayout *crumbLayout_ = nullptr;
    IconButton *backButton_ = nullptr;
    IconButton *forwardButton_ = nullptr;
    IconButton *bookmarkButton_ = nullptr;
    IconButton *openTerminalButton_ = nullptr;
    QWidget *pathEditBar_ = nullptr;
    QLabel *pathEditPrompt_ = nullptr;
    QLineEdit *pathEdit_ = nullptr;
    QShortcut *pathShortcut_ = nullptr;
    QAction *pathClearAction_ = nullptr;
    QLineEdit *filterEdit_ = nullptr;
    QWidget *searchSummaryBar_ = nullptr;
    QLabel *searchSummaryLabel_ = nullptr;
    QPushButton *searchReturnButton_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QPointer<QMenu> contextMenu_;
    QPointer<QObject> activeInlineEditor_;
    QTreeWidgetItem *renamingItem_ = nullptr;
    QString renamingSourcePath_;
    QString renamingOriginalName_;
    bool creatingEntry_ = false;
    bool creatingFile_ = false;
    QLabel *statusLabel_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QPushButton *cancelButton_ = nullptr;
    QPushButton *loadMoreButton_ = nullptr;
    QPushButton *reconnectButton_ = nullptr;
    QPushButton *retryFailedButton_ = nullptr;
    QPushButton *pauseButton_ = nullptr;
    QPushButton *queueButton_ = nullptr;
    IconButton *refreshButton_ = nullptr;
    IconButton *filterButton_ = nullptr;
    IconButton *searchButton_ = nullptr;
    IconButton *newDirButton_ = nullptr;
    IconButton *newFileButton_ = nullptr;
    IconButton *uploadButton_ = nullptr;
    IconButton *uploadDirButton_ = nullptr;
    IconButton *downloadButton_ = nullptr;
    IconButton *closeButton_ = nullptr;

    QString initialDirectory_;
    QString currentPath_;
    QStringList bookmarks_;
    QString resolvingSymlinkPath_;
    SftpRequestId resolvingSymlinkRequestId_ = kInvalidSftpRequestId;
    QVector<SftpEntry> displayEntries_;
    QString displayPath_;
    bool displayShowsSearch_ = false;
    int renderedEntryCount_ = 0;
    quint64 displayGeneration_ = 0;
    // A display refresh owns busy unless it was started by a listing request
    // that already held busy; in both cases it releases busy when it applies.
    bool displayRefreshActive_ = false;
    bool displayRefreshOwnsBusy_ = false;
    bool displayRefreshReleasesBusy_ = false;
    bool filterRefreshPending_ = false;
    QTimer *filterRefreshTimer_ = nullptr;
    std::shared_ptr<const QVector<SftpEntry>> currentEntries_;
    SortColumn sortColumn_ = SortColumn::Name;
    bool sortAscending_ = true;
    bool directoriesFirst_ = true;
    bool applyingSftpSettings_ = false;
    QStringList navigationHistory_;
    int navigationIndex_ = -1;
    int pendingHistoryIndex_ = -1;
    QString requestedPath_;
    SftpRequestId navigationRequestId_ = kInvalidSftpRequestId;
    QString homePath_;
    QStringList initialListingFallbacks_;
    QList<PendingUpload> pendingUploads_;
    SftpDirectoryDownloadScan directoryDownloadScan_;
    SftpRequestId directoryDownloadRequestId_ = kInvalidSftpRequestId;
    bool directoryDownloadBatch_ = false;
    int directoryDownloadBatchSkipped_ = 0;
    LocalUploadPlanner uploadPlanner_;
    SftpRequestId uploadMkdirRequestId_ = kInvalidSftpRequestId;
    QFutureWatcher<UploadScanResult> *uploadScanWatcher_ = nullptr;
    std::shared_ptr<std::atomic<bool>> uploadScanCancel_;
    quint64 uploadScanGeneration_ = 0;
    bool uploadScanActive_ = false;
    bool uploadDirectoryBatch_ = false;
    int uploadDirectoryBatchSkipped_ = 0;
    bool deleteBatchActive_ = false;
    bool deleteSetupComplete_ = false;
    int deleteRemaining_ = 0;
    int deleteTotalCount_ = 0;
    QStringList deleteErrors_;
    QSet<SftpRequestId> deleteRequestIds_;
    bool permissionBatchActive_ = false;
    bool permissionSetupComplete_ = false;
    int permissionRemaining_ = 0;
    int permissionTotalCount_ = 0;
    int permissionSkippedSymlinks_ = 0;
    int permissionFailedCount_ = 0;
    QStringList permissionErrors_;
    QSet<SftpRequestId> permissionRequestIds_;
    SftpDeleteScan deleteScan_;
    SftpRequestId deleteScanRequestId_ = kInvalidSftpRequestId;
    QList<EntrySelection> deleteRequestedEntries_;
    SftpTransferQueue transferQueue_;
    bool transferPaused_ = false;
    int transferRemovedCount_ = 0;
    QPointer<SftpTransferQueueDialog> transferQueueDialog_;
    bool ready_ = false;
    bool everReady_ = false;
    bool connectionClosed_ = false;
    bool reconnecting_ = false;
    bool busy_ = false;
    bool closedByUser_ = false;
    bool shutdownRequested_ = false;
    std::unique_ptr<QTemporaryDir> newFileTempDir_;
    int newFileCounter_ = 0;
    int transferRemaining_ = 0;
    int transferSucceeded_ = 0;
    int transferTotal_ = 0;
    QString transferError_;
    QString transferSuccessStatus_;
    SftpRequestId activeTransferRequestId_ = kInvalidSftpRequestId;
    bool transfersAreUploads_ = false;
    bool transferCancelRequested_ = false;
    QString filterText_;
    bool editingPath_ = false;
    QString moveSourcePath_;
    QString moveSourceName_;
    QString moveDestinationPath_;
    bool moveSourceIsDirectory_ = false;
    bool moveInProgress_ = false;
    QList<EntrySelection> clipboardEntries_;
    SftpCopyJob *copyJob_ = nullptr;
    SftpEditManager *editManager_ = nullptr;
    QString pendingNavigationStatus_;
    bool pendingViewRestore_ = false;
    QString pendingViewPath_;
    QStringList pendingSelectedPaths_;
    QString pendingCurrentPath_;
    int pendingScrollValue_ = 0;

    SftpSearchEngine searchEngine_;
    SftpRequestId searchRequestId_ = kInvalidSftpRequestId;
    SftpRequestId activeOperationRequestId_ = kInvalidSftpRequestId;
};

} // namespace zerminal
