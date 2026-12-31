#include "ui/Editors.h"

#include "core/ConfigStore.h"
#include "core/CredentialVault.h"
#include "core/SecureMemory.h"
#include "core/VaultCrypto.h"
#include "core/SshCommandBuilder.h"
#include "core/SshConfigResolver.h"
#include "core/SshQuickConnect.h"
#include "core/SshValidation.h"
#include "ui/Theme.h"
#include "ui_JumpHostEditorForm.h"
#include "ui_ProfileEditorForm.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTreeView>
#include <QVBoxLayout>
#include <QCoreApplication>

namespace zetty {

namespace {

QLabel *hintLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "hint");
    label->setWordWrap(true);
    return label;
}

QLabel *fieldLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "fieldLabel");
    return label;
}

QPushButton *addFooterButtons(ZDialog *dialog, const QString &primaryText)
{
    auto *cancel = new QPushButton(QCoreApplication::translate("zetty", "取消"), dialog);
    cancel->setProperty("role", "ghost");
    cancel->setAutoDefault(false);
    auto *primary = new QPushButton(primaryText, dialog);
    primary->setProperty("role", "primary");
    primary->setDefault(true);
    dialog->footerLayout()->addStretch(1);
    dialog->footerLayout()->addWidget(cancel);
    dialog->footerLayout()->addWidget(primary);
    QObject::connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    return primary;
}

void addLabeledRow(QGridLayout *form, int row, const QString &labelText, QWidget *field,
                   QWidget *parent)
{
    QLabel *label = fieldLabel(labelText, parent);
    label->setBuddy(field);
    form->addWidget(label, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
    form->addWidget(field, row, 1);
}

void styleDialogError(QLabel *label)
{
    label->setProperty("role", "danger");
    label->setWordWrap(true);
    label->hide();
    label->setText(QString());
}

QString choosePrivateKeyFile(QWidget *parent, const QString &currentText)
{
    const QString current = currentText.trimmed();
    const QString expanded = current.isEmpty() ? QString() : ConfigStore::expandHome(current);
    QString initialDirectory = QDir::homePath();
    if (!expanded.isEmpty()) {
        const QFileInfo info(expanded);
        if (info.exists()) {
            initialDirectory = info.isDir() ? info.absoluteFilePath() : info.absolutePath();
        } else {
            const QFileInfo parentInfo(info.absolutePath());
            if (parentInfo.exists() && parentInfo.isDir())
                initialDirectory = parentInfo.absoluteFilePath();
        }
    }

    QFileDialog dialog(nullptr, QCoreApplication::translate("zetty", "选择私钥文件"), initialDirectory,
                       QCoreApplication::translate("zetty", "所有文件 (*)"));
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setAcceptMode(QFileDialog::AcceptOpen);
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setViewMode(QFileDialog::Detail);
    dialog.resize(780, 500);
    if (parent && parent->isVisible()) {
        const QRect pg = parent->window()->frameGeometry();
        const QSize hint = dialog.sizeHint().expandedTo(dialog.size());
        dialog.move(pg.center() - QPoint(hint.width() / 2, hint.height() / 2));
    }
    if (auto *files = dialog.findChild<QTreeView *>()) {
        files->header()->setStretchLastSection(false);
        files->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        files->setColumnWidth(1, 90);
        files->setColumnWidth(2, 100);
        files->setColumnWidth(3, 150);
    }
    // Private keys normally live in ~/.ssh; keep hidden files/directories visible
    // so that the user can navigate to dot-directories without a separate toggle.
    dialog.setFilter(QDir::AllDirs | QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    dialog.setLabelText(QFileDialog::LookIn, QCoreApplication::translate("zetty", "位置："));
    dialog.setLabelText(QFileDialog::FileName, QCoreApplication::translate("zetty", "文件名："));
    dialog.setLabelText(QFileDialog::FileType, QCoreApplication::translate("zetty", "文件类型："));
    dialog.setLabelText(QFileDialog::Accept, QCoreApplication::translate("zetty", "选择"));
    dialog.setLabelText(QFileDialog::Reject, QCoreApplication::translate("zetty", "取消"));
    if (!expanded.isEmpty()) {
        const QFileInfo info(expanded);
        if (info.exists() && info.isFile()) {
            dialog.setDirectory(info.absolutePath());
            dialog.selectFile(info.absoluteFilePath());
        }
    }
    if (dialog.exec() != QDialog::Accepted)
        return QString();
    const QStringList selected = dialog.selectedFiles();
    return selected.isEmpty() ? QString() : selected.first();
}

} // namespace

/// Small modal used by the profile editor to create a new group without
/// overloading the group combo box with free-text editing.
class GroupNameDialog : public ZDialog {
public:
    explicit GroupNameDialog(const QStringList &existingGroups, QWidget *parent = nullptr,
                             const QString &title = QCoreApplication::translate("zetty", "新建分组"),
                             const QString &initialGroup = QString(),
                             const QString &ignoredGroup = QString(),
                             const QString &acceptText = QCoreApplication::translate("zetty", "创建"))
        : ZDialog(title, parent)
        , existingGroups_(existingGroups)
        , ignoredGroup_(ConfigStore::normalizedProfileGroup(ignoredGroup))
    {
        setFixedWidth(400);
        auto *form = new QWidget(this);
        auto *layout = new QVBoxLayout(form);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        QLabel *label = fieldLabel(QCoreApplication::translate("zetty", "分组路径（支持 / 多级目录）"), form);
        layout->addWidget(label);
        edit_ = new QLineEdit(form);
        edit_->setObjectName(QStringLiteral("profileGroupNameEdit"));
        edit_->setMaxLength(128);
        edit_->setPlaceholderText(QCoreApplication::translate("zetty", "例如 公司/生产/华北"));
        edit_->setText(initialGroup);
        edit_->selectAll();
        label->setBuddy(edit_);
        layout->addWidget(edit_);
        error_ = new QLabel(form);
        styleDialogError(error_);
        layout->addWidget(error_);
        bodyLayout()->addWidget(form);

        QPushButton *confirm = addFooterButtons(this, acceptText);
        connect(confirm, &QPushButton::clicked, this, &GroupNameDialog::submit);
        connect(edit_, &QLineEdit::returnPressed, this, &GroupNameDialog::submit);
        connect(edit_, &QLineEdit::textChanged, this, [this](const QString &) {
            error_->hide();
        });
        edit_->setFocus();
    }

    QString groupName() const { return groupName_; }

private:
    void submit()
    {
        const QString rawName = edit_->text().trimmed();
        if (rawName.isEmpty()) {
            error_->setText(QCoreApplication::translate("zetty", "请输入分组名称。"));
            error_->show();
            edit_->setFocus();
            return;
        }
        if (rawName.compare(QCoreApplication::translate("zetty", "未分组"), Qt::CaseInsensitive) == 0) {
            error_->setText(QCoreApplication::translate("zetty", "“未分组”是保留名称，请使用其他名称。"));
            error_->show();
            edit_->setFocus();
            return;
        }
        const QString name = ConfigStore::normalizedProfileGroup(rawName);
        if (name.isEmpty()) {
            error_->setText(QCoreApplication::translate("zetty", "分组路径无效，请使用类似“公司/生产”的名称。"));
            error_->show();
            edit_->setFocus();
            return;
        }
        const bool ignoredSame = !ignoredGroup_.isEmpty()
            && name.compare(ignoredGroup_, Qt::CaseInsensitive) == 0;
        if (!ignoredSame && existingGroups_.contains(name, Qt::CaseInsensitive)) {
            error_->setText(QCoreApplication::translate("zetty", "分组“%1”已存在，请直接在下拉列表中选择。").arg(name));
            error_->show();
            edit_->setFocus();
            return;
        }
        groupName_ = name;
        accept();
    }

    QStringList existingGroups_;
    QString ignoredGroup_;
    QLineEdit *edit_ = nullptr;
    QLabel *error_ = nullptr;
    QString groupName_;
};

class TabRenameDialog : public ZDialog {
public:
    explicit TabRenameDialog(const QString &currentTitle, QWidget *parent = nullptr)
        : ZDialog(QCoreApplication::translate("zetty", "重命名标签页"), parent)
    {
        setObjectName(QStringLiteral("tabRenameDialog"));
        setFixedWidth(420);
        auto *form = new QWidget(this);
        auto *layout = new QVBoxLayout(form);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        QLabel *label = fieldLabel(QCoreApplication::translate("zetty", "标签页名称"), form);
        layout->addWidget(label);
        edit_ = new QLineEdit(form);
        edit_->setObjectName(QStringLiteral("tabRenameEdit"));
        edit_->setMaxLength(80);
        edit_->setClearButtonEnabled(true);
        edit_->setPlaceholderText(QCoreApplication::translate("zetty", "留空恢复默认标题"));
        edit_->setText(currentTitle);
        edit_->selectAll();
        label->setBuddy(edit_);
        layout->addWidget(edit_);
        layout->addWidget(hintLabel(QCoreApplication::translate("zetty", "留空并确认可恢复默认标题。"), form));
        bodyLayout()->addWidget(form);

        QPushButton *rename = addFooterButtons(this, QCoreApplication::translate("zetty", "重命名"));
        connect(rename, &QPushButton::clicked, this, &TabRenameDialog::submit);
        connect(edit_, &QLineEdit::returnPressed, this, &TabRenameDialog::submit);
        edit_->setFocus();
    }

    QString title() const { return title_; }

private:
    void submit()
    {
        title_ = edit_->text().trimmed();
        accept();
    }

    QLineEdit *edit_ = nullptr;
    QString title_;
};

bool requestTabTitle(const QString &currentTitle, QString *title, QWidget *parent)
{
    TabRenameDialog dialog(currentTitle, parent);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    if (title)
        *title = dialog.title();
    return true;
}

bool requestProfileGroupName(const QString &title, const QString &initialGroup,
                             const QStringList &existingGroups,
                             const QString &ignoredGroup, QString *groupName,
                             QWidget *parent)
{
    GroupNameDialog dialog(existingGroups, parent, title, initialGroup,
                           ignoredGroup, QCoreApplication::translate("zetty", "确定"));
    dialog.setCenterAnchor(parent);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    if (groupName)
        *groupName = dialog.groupName();
    return true;
}

ProfileEditorDialog::ProfileEditorDialog(
    const SshProfile &profile, const QVector<JumpHost> &jumpHosts,
    const QStringList &existingGroups, QWidget *parent,
    const QVector<CredentialIdentity> &identities)
    : ZDialog(profile.id.isEmpty() ? QCoreApplication::translate("zetty", "新建 SSH 主机") : QCoreApplication::translate("zetty", "编辑 SSH 主机"),
              parent)
    , result_(profile)
    , jumpHosts_(jumpHosts)
{
    setFixedWidth(640);

    formWidget_ = new QWidget(this);
    ui_ = new Ui::ProfileEditorForm;
    ui_->setupUi(formWidget_);
    ui_->errorLabel->hide();
    ui_->resolvedConfigLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // Keep backend-specific label/control pairs inside a single stacked row so
    // toggling OpenSSH <-> Builtin SSH never shifts rows or dialog height.
    backendLabelStack_ = new QStackedWidget(formWidget_);
    backendLabelStack_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    ui_->formGrid->removeWidget(ui_->extraArgsLabel);
    ui_->formGrid->removeWidget(ui_->authLabel);
    backendLabelStack_->addWidget(ui_->extraArgsLabel);
    backendLabelStack_->addWidget(ui_->authLabel);
    ui_->formGrid->addWidget(backendLabelStack_, 7, 0);

    backendControlStack_ = new QStackedWidget(formWidget_);
    backendControlStack_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ui_->formGrid->removeWidget(ui_->extraArgsEdit);
    ui_->formGrid->removeWidget(ui_->authCombo);
    backendControlStack_->addWidget(ui_->extraArgsEdit);
    backendControlStack_->addWidget(ui_->authCombo);
    ui_->formGrid->addWidget(backendControlStack_, 7, 1);

    // Reserve space for the "解析" button when hidden so "主机" and "端口" stay fixed.
    QSizePolicy resolvePolicy = ui_->resolveConfigButton->sizePolicy();
    resolvePolicy.setRetainSizeWhenHidden(true);
    ui_->resolveConfigButton->setSizePolicy(resolvePolicy);

    // Lock column 0 to the widest label across all modes (including proxy fields).
    int maxLabelWidth = 68;
    const QLabel *rowLabels[] = {
        ui_->nameLabel, ui_->groupLabel, ui_->backendLabel, ui_->hostLabel,
        ui_->userLabel, ui_->identityLabel, ui_->authLabel, ui_->extraArgsLabel,
        ui_->jumpLabel, ui_->proxyTypeLabel, ui_->proxyEndpointLabel,
        ui_->proxyUsernameLabel,
    };
    for (const QLabel *label : rowLabels) {
        if (label)
            maxLabelWidth = qMax(maxLabelWidth, label->sizeHint().width());
    }
    ui_->formGrid->setColumnMinimumWidth(0, maxLabelWidth);
    ui_->portSpin->setFixedWidth(100);
    bodyLayout()->addWidget(formWidget_);

    ui_->formGrid->setColumnStretch(1, 1);
    ui_->jumpLabel->setAlignment(
        Qt::AlignLeft | (jumpHosts_.size() <= 1 ? Qt::AlignVCenter : Qt::AlignTop));

    ui_->nameEdit->setText(profile.name);
    ui_->groupCombo->addItem(QCoreApplication::translate("zetty", "未分组"));
    for (const QString &group : existingGroups)
        addGroupOption(group);
    if (profile.group.isEmpty()) {
        ui_->groupCombo->setCurrentIndex(0);
    } else {
        const int groupIndex = addGroupOption(profile.group);
        if (groupIndex >= 0)
            ui_->groupCombo->setCurrentIndex(groupIndex);
    }
    connect(ui_->newGroupButton, &QPushButton::clicked, this,
            &ProfileEditorDialog::createGroup);
    ui_->hostEdit->setText(profile.host);
    ui_->portSpin->setRange(1, 65535);
    ui_->portSpin->setValue(qBound(1, profile.port, 65535));
    ui_->userEdit->setText(profile.user);
    ui_->identityEdit->setText(profile.identityFile);
    ui_->extraArgsEdit->setText(profile.extraArgs);

    ui_->backendCombo->addItem(QCoreApplication::translate("zetty", "OpenSSH（系统 ssh）"),
                               sshBackendToString(SshBackend::OpenSsh));
    ui_->backendCombo->addItem(QCoreApplication::translate("zetty", "内置 SSH（libssh2 + 保险库）"),
                               sshBackendToString(SshBackend::Builtin));
    ui_->backendCombo->setCurrentIndex(qMax(
        0, ui_->backendCombo->findData(sshBackendToString(profile.backend))));

    ui_->authCombo->addItem(QCoreApplication::translate("zetty", "自动（推荐）"), QStringLiteral("auto"));
    ui_->authCombo->addItem(QCoreApplication::translate("zetty", "密码"), QStringLiteral("password"));
    ui_->authCombo->addItem(QCoreApplication::translate("zetty", "键盘交互 / OTP"),
                            QStringLiteral("keyboard-interactive"));
    ui_->authCombo->addItem(QCoreApplication::translate("zetty", "公钥文件"), QStringLiteral("publickey"));
    ui_->authCombo->addItem(QStringLiteral("SSH Agent"), QStringLiteral("agent"));
    ui_->authCombo->setCurrentIndex(qMax(
        0, ui_->authCombo->findData(sshAuthMethodToString(profile.authMethod))));

    ui_->proxyTypeCombo->addItem(QCoreApplication::translate("zetty", "不使用代理"),
                                 proxyTypeToString(ProxyType::None));
    ui_->proxyTypeCombo->addItem(QStringLiteral("SOCKS5"),
                                 proxyTypeToString(ProxyType::Socks5));
    ui_->proxyTypeCombo->addItem(QStringLiteral("HTTP（CONNECT）"),
                                 proxyTypeToString(ProxyType::Http));
    ui_->proxyTypeCombo->setCurrentIndex(qMax(
        0, ui_->proxyTypeCombo->findData(proxyTypeToString(profile.proxy.type))));
    ui_->proxyHostEdit->setText(profile.proxy.host);
    ui_->proxyPortSpin->setRange(1, 65535);
    const int initialProxyPort = profile.proxy.port > 0
        ? profile.proxy.port
        : (profile.proxy.type == ProxyType::Http ? 8080 : 1080);
    ui_->proxyPortSpin->setValue(qBound(1, initialProxyPort, 65535));
    ui_->proxyAuthCheck->setChecked(profile.proxy.authEnabled);
    ui_->proxyUsernameEdit->setText(profile.proxy.username);

    for (const JumpHost &jump : jumpHosts_) {
        QString text = jump.name;
        QString address = jump.user.isEmpty() ? jump.host
                                              : jump.user + QLatin1Char('@') + jump.host;
        if (jump.port != 22)
            address += QLatin1Char(':') + QString::number(jump.port);
        text += QStringLiteral("  ·  ") + address;
        auto *item = new QListWidgetItem(text, ui_->jumpList);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(profile.jumpHostIds.contains(jump.id) ? Qt::Checked : Qt::Unchecked);
        item->setData(Qt::UserRole, jump.id);
        item->setToolTip(text);
    }
    if (jumpHosts_.isEmpty()) {
        ui_->jumpList->hide();
        ui_->jumpUpButton->hide();
        ui_->jumpDownButton->hide();
        ui_->jumpHintLabel->setText(QCoreApplication::translate("zetty", "尚未创建跳板机，可在设置中新建。"));
    } else {
        ui_->jumpUpButton->setVisible(jumpHosts_.size() > 1);
        ui_->jumpDownButton->setVisible(jumpHosts_.size() > 1);
        ui_->jumpHintLabel->setText(jumpHosts_.size() > 1
            ? QCoreApplication::translate("zetty", "按列表顺序连接，可多选。") : QString());
    }
    ui_->jumpList->setFixedHeight(qBound(48, int(jumpHosts_.size()) * 36 + 14, 122));
    ui_->jumpHintLabel->setVisible(jumpHosts_.size() != 1);
    ui_->jumpLayout->setSpacing(jumpHosts_.size() == 1 ? 0 : 6);
    ui_->jumpButtonsLayout->setStretch(2, 1);

    // Reserve enough height for the longer backend hint string so switching
    // backends never resizes the dialog vertically.
    const QString openSshHint =
        QCoreApplication::translate("zetty", "使用系统 SSH 和 ~/.ssh/config，连接时在终端中完成认证。");
    const QString builtinHint =
        QCoreApplication::translate("zetty", "支持密码、键盘交互/OTP、公钥与 SSH Agent。使用公钥认证时，请保留同名的 .pub 文件。");
    const int hintWidth = 596;
    ui_->backendHintLabel->setText(openSshHint);
    const int openSshHeight = ui_->backendHintLabel->heightForWidth(hintWidth);
    ui_->backendHintLabel->setText(builtinHint);
    const int builtinHeight = ui_->backendHintLabel->heightForWidth(hintWidth);
    ui_->backendHintLabel->setMinimumHeight(
        qMax(ui_->backendHintLabel->fontMetrics().lineSpacing(),
             qMax(openSshHeight, builtinHeight)));

    updateJumpButtons();
    updateBackendUi();
    updateProxyUi();

    connect(ui_->browseIdentityButton, &QPushButton::clicked, this,
            &ProfileEditorDialog::browseIdentity);
    connect(ui_->resolveConfigButton, &QPushButton::clicked, this,
            &ProfileEditorDialog::showResolvedConfig);
    connect(ui_->hostEdit, &QLineEdit::textChanged, this,
            [this]() { ui_->resolvedConfigLabel->hide(); });
    connect(ui_->backendCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { updateBackendUi(); updateProxyUi(); });
    connect(ui_->proxyTypeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                const ProxyType next =
                    proxyTypeFromString(ui_->proxyTypeCombo->currentData().toString());
                const int currentPort = ui_->proxyPortSpin->value();
                if (next == ProxyType::Http && currentPort == 1080)
                    ui_->proxyPortSpin->setValue(8080);
                else if (next == ProxyType::Socks5 && currentPort == 8080)
                    ui_->proxyPortSpin->setValue(1080);
                updateProxyUi();
            });
    connect(ui_->proxyAuthCheck, &QCheckBox::toggled, this,
            [this](bool) { updateProxyUi(); });
    connect(ui_->jumpList, &QListWidget::itemChanged, this,
            [this](QListWidgetItem *) { updateProxyUi(); });
    connect(ui_->jumpUpButton, &QPushButton::clicked, this, [this]() { moveJump(-1); });
    connect(ui_->jumpDownButton, &QPushButton::clicked, this, [this]() { moveJump(1); });
    connect(ui_->jumpList, &QListWidget::currentRowChanged, this,
            [this](int) { updateJumpButtons(); });

    if (!identities.isEmpty() || !profile.credentialIdentityId.isEmpty()) {
        auto *idRow = new QWidget(this);
        auto *idLayout = new QHBoxLayout(idRow);
        idLayout->setContentsMargins(0, 6, 0, 0);
        idLayout->setSpacing(10);
        auto *idLabel = fieldLabel(QCoreApplication::translate("zetty", "共享凭据身份"), idRow);
        identityCombo_ = new QComboBox(idRow);
        identityCombo_->setObjectName(QStringLiteral("profileCredentialIdentityCombo"));
        identityCombo_->addItem(QCoreApplication::translate("zetty", "不使用（使用主机独立凭据）"), QString());
        for (const CredentialIdentity &ci : identities) {
            const QString text = ci.username.isEmpty()
                ? ci.name
                : QStringLiteral("%1 (%2)").arg(ci.name, ci.username);
            identityCombo_->addItem(text, ci.id);
        }
        const int idx = identityCombo_->findData(profile.credentialIdentityId);
        identityCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
        idLayout->addWidget(idLabel);
        idLayout->addWidget(identityCombo_, 1);
        bodyLayout()->addWidget(idRow);
    }

    QPushButton *save = addFooterButtons(this, QCoreApplication::translate("zetty", "保存"));
    connect(save, &QPushButton::clicked, this, &ProfileEditorDialog::submit);
    ui_->nameEdit->setFocus();
}

ProfileEditorDialog::~ProfileEditorDialog()
{
    delete ui_;
}

void ProfileEditorDialog::updateBackendUi()
{
    const SshBackend backend =
        sshBackendFromString(ui_->backendCombo->currentData().toString());
    const bool builtin = backend == SshBackend::Builtin;
    if (backendLabelStack_) {
        backendLabelStack_->setCurrentWidget(
            builtin ? static_cast<QWidget *>(ui_->authLabel)
                    : static_cast<QWidget *>(ui_->extraArgsLabel));
    }
    if (backendControlStack_) {
        backendControlStack_->setCurrentWidget(
            builtin ? static_cast<QWidget *>(ui_->authCombo)
                    : static_cast<QWidget *>(ui_->extraArgsEdit));
    }
    ui_->resolveConfigButton->setVisible(!builtin);
    if (builtin)
        ui_->resolvedConfigLabel->hide();
    ui_->backendHintLabel->setText(
        builtin
            ? QCoreApplication::translate("zetty", "支持密码、键盘交互/OTP、公钥与 SSH Agent。使用公钥认证时，请保留同名的 .pub 文件。")
            : QCoreApplication::translate("zetty", "使用系统 SSH 和 ~/.ssh/config，连接时在终端中完成认证。"));
}

void ProfileEditorDialog::updateProxyUi()
{
    const ProxyType type =
        proxyTypeFromString(ui_->proxyTypeCombo->currentData().toString());
    const bool enabled = type != ProxyType::None;
    const bool auth = enabled && ui_->proxyAuthCheck->isChecked();
    ui_->proxyEndpointLabel->setVisible(enabled);
    ui_->proxyEndpointWidget->setVisible(enabled);
    ui_->proxyAuthCheck->setVisible(enabled);
    ui_->proxyUsernameLabel->setVisible(auth);
    ui_->proxyUsernameEdit->setVisible(auth);
    ui_->proxyUsernameEdit->setEnabled(auth);

    bool hasJump = false;
    for (int i = 0; i < ui_->jumpList->count(); ++i) {
        if (ui_->jumpList->item(i)->checkState() == Qt::Checked) {
            hasJump = true;
            break;
        }
    }
    if (!enabled) {
        ui_->proxyHintLabel->hide();
        return;
    }
    QString hint = auth
        ? QCoreApplication::translate("zetty", "代理密码在连接时输入，可保存到加密密码保险库（不写入明文配置）。")
        : QCoreApplication::translate("zetty", "内置 SSH 与 OpenSSH 均通过内置代理桥接支持 SOCKS5 / HTTP CONNECT，无需外部 nc。");
    if (hasJump)
        hint += QCoreApplication::translate("zetty", " 已配置跳板机，代理将仅作用于第一跳。");
    ui_->proxyHintLabel->setText(hint);
    ui_->proxyHintLabel->show();
}

void ProfileEditorDialog::showResolvedConfig()
{
    if (sshBackendFromString(ui_->backendCombo->currentData().toString())
        != SshBackend::OpenSsh) {
        return;
    }
    const QString host = ui_->hostEdit->text().trimmed();
    if (host.isEmpty()) {
        setError(QCoreApplication::translate("zetty", "请先填写主机地址，再解析 SSH 配置。"));
        ui_->hostEdit->setFocus();
        return;
    }
    const SshResolvedConfig resolved = resolveSshConfigHost(host);
    if (!resolved.ok) {
        ui_->resolvedConfigLabel->hide();
        setError(QCoreApplication::translate("zetty", "SSH 配置解析失败：%1").arg(resolved.error));
        return;
    }
    setError(QString());
    QStringList lines;
    lines.append(QCoreApplication::translate("zetty", "系统 ssh 解析“%1”：").arg(resolved.host));
    lines.append(QStringLiteral("HostName：%1").arg(resolved.hostName));
    if (!resolved.user.isEmpty())
        lines.append(QStringLiteral("User：%1").arg(resolved.user));
    lines.append(QStringLiteral("Port：%1").arg(resolved.port));
    for (const QString &identity : resolved.identityFiles)
        lines.append(QStringLiteral("IdentityFile：%1").arg(identity));
    if (!resolved.proxyJump.isEmpty())
        lines.append(QStringLiteral("ProxyJump：%1").arg(resolved.proxyJump));
    if (!resolved.proxyCommand.isEmpty())
        lines.append(QStringLiteral("ProxyCommand：%1").arg(resolved.proxyCommand));
    ui_->resolvedConfigLabel->setText(lines.join(QLatin1Char('\n')));
    ui_->resolvedConfigLabel->show();
}

void ProfileEditorDialog::updateJumpButtons()
{
    if (jumpHosts_.isEmpty()) {
        ui_->jumpUpButton->setEnabled(false);
        ui_->jumpDownButton->setEnabled(false);
        return;
    }
    const int row = ui_->jumpList->currentRow();
    ui_->jumpUpButton->setEnabled(row > 0);
    ui_->jumpDownButton->setEnabled(row >= 0 && row < ui_->jumpList->count() - 1);
}

void ProfileEditorDialog::moveJump(int delta)
{
    const int row = ui_->jumpList->currentRow();
    const int target = row + delta;
    if (row < 0 || target < 0 || target >= ui_->jumpList->count())
        return;
    QListWidgetItem *item = ui_->jumpList->takeItem(row);
    ui_->jumpList->insertItem(target, item);
    ui_->jumpList->setCurrentRow(target);
    updateJumpButtons();
}

void ProfileEditorDialog::browseIdentity()
{
    QPointer<ProfileEditorDialog> self(this);
    const QString chosen = choosePrivateKeyFile(this, ui_->identityEdit->text());
    if (!self || !self->ui_)
        return;
    if (!chosen.isEmpty())
        self->ui_->identityEdit->setText(chosen);
}

int ProfileEditorDialog::addGroupOption(const QString &group)
{
    const QString name = group.trimmed();
    if (name.isEmpty() || name.compare(QCoreApplication::translate("zetty", "未分组"), Qt::CaseInsensitive) == 0)
        return -1;
    for (int i = 1; i < ui_->groupCombo->count(); ++i) {
        if (ui_->groupCombo->itemText(i).compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    int insertAt = ui_->groupCombo->count();
    for (int i = 1; i < ui_->groupCombo->count(); ++i) {
        if (ui_->groupCombo->itemText(i).compare(name, Qt::CaseInsensitive) > 0) {
            insertAt = i;
            break;
        }
    }
    ui_->groupCombo->insertItem(insertAt, name);
    return insertAt;
}

void ProfileEditorDialog::createGroup()
{
    QStringList groups;
    for (int i = 1; i < ui_->groupCombo->count(); ++i)
        groups.append(ui_->groupCombo->itemText(i));
    QPointer<ProfileEditorDialog> self(this);
    GroupNameDialog dialog(groups);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self || !self->ui_)
        return;
    const int index = addGroupOption(dialog.groupName());
    if (index >= 0)
        ui_->groupCombo->setCurrentIndex(index);
}

void ProfileEditorDialog::setError(const QString &message)
{
    ui_->errorLabel->setText(message);
    ui_->errorLabel->setVisible(!message.isEmpty());
}

void ProfileEditorDialog::submit()
{
    const QString name = ui_->nameEdit->text().trimmed();
    const QString host = ui_->hostEdit->text().trimmed();
    const QString user = ui_->userEdit->text().trimmed();
    const QString identity = ui_->identityEdit->text().trimmed();
    const QString extraArgs = ui_->extraArgsEdit->text().trimmed();
    const SshBackend backend =
        sshBackendFromString(ui_->backendCombo->currentData().toString());
    const SshAuthMethod auth =
        sshAuthMethodFromString(ui_->authCombo->currentData().toString());
    QString group = ui_->groupCombo->currentText().trimmed();
    if (group == QCoreApplication::translate("zetty", "未分组")) {
        group.clear();
    } else if (!group.isEmpty()) {
        for (int i = 1; i < ui_->groupCombo->count(); ++i) {
            const QString candidate = ui_->groupCombo->itemText(i);
            if (candidate.compare(group, Qt::CaseInsensitive) == 0) {
                group = candidate;
                break;
            }
        }
    }

    if (name.isEmpty()) {
        setError(QCoreApplication::translate("zetty", "请填写主机名称。"));
        ui_->nameEdit->setFocus();
        return;
    }
    if (!isValidSshHost(host)) {
        setError(QCoreApplication::translate("zetty", "主机地址不能为空，不能包含空格或 @，且不能以 - 开头。"));
        ui_->hostEdit->setFocus();
        return;
    }
    if (!isValidSshUser(user)) {
        setError(QCoreApplication::translate("zetty", "用户名不能包含空格或 @，且不能以 - 开头。"));
        ui_->userEdit->setFocus();
        return;
    }
    if (backend == SshBackend::Builtin && user.isEmpty()) {
        setError(QCoreApplication::translate("zetty", "内置 SSH 必须填写用户名。"));
        ui_->userEdit->setFocus();
        return;
    }
    if (backend == SshBackend::Builtin && auth == SshAuthMethod::PublicKey
        && identity.isEmpty()) {
        setError(QCoreApplication::translate("zetty", "内置 SSH 使用公钥认证时必须填写私钥文件。"));
        ui_->identityEdit->setFocus();
        return;
    }
    if (backend == SshBackend::OpenSsh && !extraArgs.isEmpty()) {
        bool ok = true;
        QString parseError;
        const QStringList parsedExtra =
            SshCommandBuilder::splitArguments(extraArgs, &ok, &parseError);
        if (!ok) {
            setError(parseError);
            ui_->extraArgsEdit->setFocus();
            return;
        }
        const ProxyType selectedProxy =
            proxyTypeFromString(ui_->proxyTypeCombo->currentData().toString());
        if (selectedProxy != ProxyType::None
            && SshCommandBuilder::extraArgsConflictWithProxy(parsedExtra)) {
            setError(QCoreApplication::translate("zetty",
                "已启用原生代理，请移除附加 SSH 参数中的 ProxyCommand / ProxyJump / -J"));
            ui_->extraArgsEdit->setFocus();
            return;
        }
    }

    ProxyConfig proxy;
    proxy.type = proxyTypeFromString(ui_->proxyTypeCombo->currentData().toString());
    if (proxy.isEnabled()) {
        proxy.host = normalizeProxyHost(ui_->proxyHostEdit->text());
        proxy.port = ui_->proxyPortSpin->value();
        proxy.authEnabled = ui_->proxyAuthCheck->isChecked();
        proxy.username = ui_->proxyUsernameEdit->text().trimmed();
        if (!proxy.authEnabled)
            proxy.username.clear();
        const QString proxyError = proxyConfigValidationError(proxy);
        if (!proxyError.isEmpty()) {
            setError(proxyError);
            if (!isValidProxyHost(proxy.host))
                ui_->proxyHostEdit->setFocus();
            else if (!isValidSshPort(proxy.port))
                ui_->proxyPortSpin->setFocus();
            else
                ui_->proxyUsernameEdit->setFocus();
            return;
        }
    }

    result_.name = name;
    result_.group = group;
    result_.host = host;
    result_.port = ui_->portSpin->value();
    result_.user = user;
    result_.identityFile = identity;
    result_.extraArgs = extraArgs;
    result_.backend = backend;
    result_.authMethod = auth;
    result_.proxy = proxy;
    if (identityCombo_)
        result_.credentialIdentityId = identityCombo_->currentData().toString();
    result_.jumpHostIds.clear();
    for (int i = 0; i < ui_->jumpList->count(); ++i) {
        const QListWidgetItem *item = ui_->jumpList->item(i);
        if (item->checkState() == Qt::Checked)
            result_.jumpHostIds.append(item->data(Qt::UserRole).toString());
    }
    accept();
}

JumpHostEditorDialog::JumpHostEditorDialog(
    const JumpHost &jumpHost, QWidget *parent,
    const QVector<CredentialIdentity> &identities)
    : ZDialog(jumpHost.id.isEmpty() ? QCoreApplication::translate("zetty", "新建跳板机") : QCoreApplication::translate("zetty", "编辑跳板机"),
              parent)
    , result_(jumpHost)
{
    setFixedWidth(580);

    formWidget_ = new QWidget(this);
    ui_ = new Ui::JumpHostEditorForm;
    ui_->setupUi(formWidget_);
    ui_->errorLabel->hide();
    ui_->formGrid->setColumnMinimumWidth(0, 68);
    ui_->portSpin->setFixedWidth(100);
    bodyLayout()->addWidget(formWidget_);

    ui_->formGrid->setColumnStretch(1, 1);
    ui_->nameEdit->setText(jumpHost.name);
    ui_->hostEdit->setText(jumpHost.host);
    ui_->portSpin->setRange(1, 65535);
    ui_->portSpin->setValue(qBound(1, jumpHost.port, 65535));
    ui_->userEdit->setText(jumpHost.user);
    ui_->identityEdit->setText(jumpHost.identityFile);

    ui_->authCombo->addItem(QCoreApplication::translate("zetty", "自动（推荐）"), QStringLiteral("auto"));
    ui_->authCombo->addItem(QCoreApplication::translate("zetty", "密码"), QStringLiteral("password"));
    ui_->authCombo->addItem(QCoreApplication::translate("zetty", "键盘交互 / OTP"),
                            QStringLiteral("keyboard-interactive"));
    ui_->authCombo->addItem(QCoreApplication::translate("zetty", "公钥文件"), QStringLiteral("publickey"));
    ui_->authCombo->addItem(QStringLiteral("SSH Agent"), QStringLiteral("agent"));
    ui_->authCombo->setCurrentIndex(qMax(
        0, ui_->authCombo->findData(sshAuthMethodToString(jumpHost.authMethod))));

    connect(ui_->browseIdentityButton, &QPushButton::clicked, this,
            &JumpHostEditorDialog::browseIdentity);
    if (!identities.isEmpty() || !jumpHost.credentialIdentityId.isEmpty()) {
        auto *idRow = new QWidget(this);
        auto *idLayout = new QHBoxLayout(idRow);
        idLayout->setContentsMargins(0, 6, 0, 0);
        idLayout->setSpacing(10);
        auto *idLabel = fieldLabel(QCoreApplication::translate("zetty", "共享凭据身份"), idRow);
        identityCombo_ = new QComboBox(idRow);
        identityCombo_->setObjectName(QStringLiteral("jumpCredentialIdentityCombo"));
        identityCombo_->addItem(QCoreApplication::translate("zetty", "不使用（使用跳板机独立凭据）"), QString());
        for (const CredentialIdentity &ci : identities) {
            const QString text = ci.username.isEmpty()
                ? ci.name
                : QStringLiteral("%1 (%2)").arg(ci.name, ci.username);
            identityCombo_->addItem(text, ci.id);
        }
        const int idx = identityCombo_->findData(jumpHost.credentialIdentityId);
        identityCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
        idLayout->addWidget(idLabel);
        idLayout->addWidget(identityCombo_, 1);
        bodyLayout()->addWidget(idRow);
    }
    QPushButton *save = addFooterButtons(this, QCoreApplication::translate("zetty", "保存"));
    connect(save, &QPushButton::clicked, this, &JumpHostEditorDialog::submit);
    ui_->nameEdit->setFocus();
}

JumpHostEditorDialog::~JumpHostEditorDialog()
{
    delete ui_;
}

void JumpHostEditorDialog::browseIdentity()
{
    const QString chosen = choosePrivateKeyFile(this, ui_->identityEdit->text());
    if (!chosen.isEmpty())
        ui_->identityEdit->setText(chosen);
}

void JumpHostEditorDialog::setError(const QString &message)
{
    ui_->errorLabel->setText(message);
    ui_->errorLabel->setVisible(!message.isEmpty());
}

void JumpHostEditorDialog::submit()
{
    const QString name = ui_->nameEdit->text().trimmed();
    const QString host = ui_->hostEdit->text().trimmed();
    const QString user = ui_->userEdit->text().trimmed();
    const QString identity = ui_->identityEdit->text().trimmed();
    const SshAuthMethod auth =
        sshAuthMethodFromString(ui_->authCombo->currentData().toString());
    if (name.isEmpty()) {
        setError(QCoreApplication::translate("zetty", "请填写跳板机名称。"));
        ui_->nameEdit->setFocus();
        return;
    }
    if (!isValidSshHost(host)) {
        setError(QCoreApplication::translate("zetty", "主机地址不能为空，不能包含空格或 @，且不能以 - 开头。"));
        ui_->hostEdit->setFocus();
        return;
    }
    if (!isValidSshUser(user)) {
        setError(QCoreApplication::translate("zetty", "用户名不能包含空格或 @，且不能以 - 开头。"));
        ui_->userEdit->setFocus();
        return;
    }
    if (auth == SshAuthMethod::PublicKey && identity.isEmpty()) {
        setError(QCoreApplication::translate("zetty", "使用公钥认证时必须填写私钥文件。"));
        ui_->identityEdit->setFocus();
        return;
    }
    result_.name = name;
    result_.host = host;
    result_.port = ui_->portSpin->value();
    result_.user = user;
    result_.identityFile = identity;
    result_.authMethod = auth;
    if (identityCombo_)
        result_.credentialIdentityId = identityCombo_->currentData().toString();
    accept();
}

SecretPromptDialog::SecretPromptDialog(const SshPromptRequest &request, QWidget *parent)
    : ZDialog(QCoreApplication::translate("zetty", "SSH 身份验证"), parent)
    , request_(request)
{
    const bool password = request.type == SshPromptRequest::Type::Password;
    const bool passphrase = request.type == SshPromptRequest::Type::Passphrase;
    const bool interactive = request.type == SshPromptRequest::Type::KeyboardInteractive;
    const bool socks = request.type == SshPromptRequest::Type::SocksPassword;
    const bool proxy = request.type == SshPromptRequest::Type::ProxyPassword;

    if (password)
        setDialogTitle(QCoreApplication::translate("zetty", "输入 SSH 密码"));
    else if (passphrase)
        setDialogTitle(QCoreApplication::translate("zetty", "输入私钥口令"));
    else if (socks)
        setDialogTitle(QCoreApplication::translate("zetty", "输入 SOCKS5 密码"));
    else if (proxy)
        setDialogTitle(QCoreApplication::translate("zetty", "输入代理密码"));
    else if (interactive) {
        QString title = QCoreApplication::translate("zetty", "SSH 二次验证");
        if (request.promptCount > 1) {
            title += QStringLiteral("（%1/%2）")
                         .arg(request.promptIndex + 1)
                         .arg(request.promptCount);
        }
        setDialogTitle(title);
    }

    error_ = new QLabel(this);
    styleDialogError(error_);
    bodyLayout()->addWidget(error_);

    auto *heading = new QLabel(this);
    QString headingText;
    if (password)
        headingText = QCoreApplication::translate("zetty", "需要 SSH 密码");
    else if (passphrase)
        headingText = QCoreApplication::translate("zetty", "私钥受口令保护");
    else if (socks)
        headingText = QCoreApplication::translate("zetty", "需要 SOCKS5 密码");
    else if (proxy)
        headingText = QCoreApplication::translate("zetty", "需要代理密码");
    else
        headingText = QCoreApplication::translate("zetty", "远程主机要求验证");
    heading->setText(headingText);
    heading->setFont(uiFont(17, QFont::DemiBold));
    bodyLayout()->addWidget(heading);

    QString detailText = request.hopTitle;
    if (!request.hopTitle.isEmpty())
        detailText += QLatin1Char('\n');
    if (socks || proxy) {
        if (!request.host.isEmpty()) {
            QString address = request.host;
            if (request.port > 0)
                address += QLatin1Char(':') + QString::number(request.port);
            detailText += QCoreApplication::translate("zetty", "代理地址：%1").arg(address);
        }
        if (!request.user.isEmpty()) {
            if (!detailText.isEmpty() && !detailText.endsWith(QLatin1Char('\n')))
                detailText += QLatin1Char('\n');
            detailText += QCoreApplication::translate("zetty", "用户名：%1").arg(request.user);
        }
    } else if (password || interactive) {
        QString address = request.host;
        if (!request.user.isEmpty())
            address = request.user + QLatin1Char('@') + request.host;
        if (request.port > 0)
            address += QLatin1Char(':') + QString::number(request.port);
        detailText += address;
    }
    if (passphrase) {
        detailText = request.hopTitle;
        if (!request.identityFile.isEmpty())
            detailText += QLatin1Char('\n') + request.identityFile;
    }
    if (interactive) {
        if (request.promptCount > 1) {
            if (!detailText.isEmpty())
                detailText += QLatin1Char('\n');
            detailText += QCoreApplication::translate("zetty", "第 %1/%2 项")
                              .arg(request.promptIndex + 1)
                              .arg(request.promptCount);
        }
        if (!request.instruction.isEmpty())
            detailText += QLatin1Char('\n') + request.instruction;
        if (!request.promptText.isEmpty())
            detailText += QLatin1Char('\n') + request.promptText;
    }
    auto *details = new QLabel(detailText, this);
    details->setProperty("role", "subtitle");
    details->setWordWrap(true);
    details->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bodyLayout()->addWidget(details);

    secret_ = new QLineEdit(this);
    secret_->setEchoMode((interactive && request.echo) ? QLineEdit::Normal : QLineEdit::Password);
    secret_->setPlaceholderText(
        proxy ? QCoreApplication::translate("zetty", "代理密码")
              : (socks ? QCoreApplication::translate("zetty", "SOCKS5 密码")
                       : (passphrase ? QCoreApplication::translate("zetty", "私钥口令")
                                     : (password ? QCoreApplication::translate("zetty", "SSH 密码")
                                                 : QCoreApplication::translate("zetty", "验证信息")))));
    secret_->setMaxLength(1024);
    secret_->setMinimumHeight(36);
    bodyLayout()->addWidget(secret_);

    const bool canRemember =
        (!request.vaultKey.isEmpty() || !request.fallbackVaultKey.isEmpty())
        && (password || passphrase || socks || proxy);
    if (canRemember) {
        remember_ = new QCheckBox(QCoreApplication::translate("zetty", "保存到密码保险库（主密码加密）"), this);
        remember_->setChecked(false);
        bodyLayout()->addWidget(remember_);
    }

    bodyLayout()->addWidget(hintLabel(
        canRemember ? QCoreApplication::translate("zetty", "默认仅用于本次连接。勾选保存后，凭据会写入本机加密保险库。")
                    : QCoreApplication::translate("zetty", "验证信息仅用于本次连接。"),
        this));
    bodyLayout()->addStretch(1);

    QPushButton *primary = addFooterButtons(this, QCoreApplication::translate("zetty", "继续"));
    connect(primary, &QPushButton::clicked, this, &SecretPromptDialog::submit);
    secret_->setFocus();
    setFixedWidth(520);
}

SecretPromptDialog::~SecretPromptDialog()
{
    if (secret_)
        secret_->clear();
    cleanseString(&response_.secret);
}

SshPromptResponse SecretPromptDialog::takeResponse()
{
    SshPromptResponse result = std::move(response_);
    response_ = SshPromptResponse();
    if (secret_)
        secret_->clear();
    return result;
}

void SecretPromptDialog::setError(const QString &message)
{
    error_->setText(message);
    error_->setVisible(!message.isEmpty());
}

void SecretPromptDialog::submit()
{
    QString secret = secret_->text();
    StringCleanser secretCleanser(&secret);
    if (secret.isEmpty() && request_.type != SshPromptRequest::Type::KeyboardInteractive) {
        setError(QCoreApplication::translate("zetty", "请输入所需凭据。"));
        secret_->setFocus();
        return;
    }
    if (request_.type == SshPromptRequest::Type::SocksPassword
        && secret.toUtf8().size() > 255) {
        setError(QCoreApplication::translate("zetty", "SOCKS5 密码不能超过 255 字节。"));
        secret_->setFocus();
        return;
    }
    cleanseString(&response_.secret);
    response_.accepted = true;
    response_.secret = secret;
    response_.remember = remember_ && remember_->isChecked();
    secret_->clear();
    accept();
}

HostKeyPromptDialog::HostKeyPromptDialog(const SshPromptRequest &request, QWidget *parent)
    : ZDialog(QCoreApplication::translate("zetty", "确认主机密钥"), parent)
{
    auto *heading = new QLabel(QCoreApplication::translate("zetty", "首次连接到该主机"), this);
    heading->setFont(uiFont(17, QFont::DemiBold));
    bodyLayout()->addWidget(heading);

    QString detailText = request.hopTitle;
    if (!detailText.isEmpty())
        detailText += QLatin1Char('\n');
    QString address = request.host;
    if (!request.user.isEmpty())
        address = request.user + QLatin1Char('@') + request.host;
    if (request.port > 0)
        address += QLatin1Char(':') + QString::number(request.port);
    detailText += address;
    auto *details = new QLabel(detailText, this);
    details->setProperty("role", "subtitle");
    details->setWordWrap(true);
    bodyLayout()->addWidget(details);

    auto *fpTitle = new QLabel(QCoreApplication::translate("zetty", "主机密钥指纹（%1）").arg(request.keyTypeName), this);
    fpTitle->setProperty("role", "fieldLabel");
    bodyLayout()->addWidget(fpTitle);

    auto *fingerprint = new QLabel(request.fingerprint, this);
    fingerprint->setTextInteractionFlags(Qt::TextSelectableByMouse);
    fingerprint->setWordWrap(true);
    fingerprint->setFont(uiFont(15, QFont::Medium));
    fingerprint->setStyleSheet(QStringLiteral("padding: 10px 12px; border-radius: 8px;"));
    bodyLayout()->addWidget(fingerprint);

    auto *warning = new QLabel(
        QCoreApplication::translate("zetty", "请通过可信渠道核对指纹。如果该主机之前连接过而指纹发生了变化，请拒绝连接。"),
        this);
    warning->setProperty("role", "warning");
    warning->setWordWrap(true);
    bodyLayout()->addWidget(warning);

    auto *known = new QLabel(
        QStringLiteral("known_hosts：%1").arg(request.knownHostsPath), this);
    known->setProperty("role", "hint");
    known->setWordWrap(true);
    known->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bodyLayout()->addWidget(known);

    auto *remember = new QCheckBox(QCoreApplication::translate("zetty", "接受并保存到 known_hosts（下次不再询问）"), this);
    remember->setChecked(true);
    bodyLayout()->addWidget(remember);
    bodyLayout()->addStretch(1);

    auto *rejectButton = new QPushButton(QCoreApplication::translate("zetty", "拒绝"), this);
    rejectButton->setAutoDefault(false);
    auto *acceptButton = new QPushButton(QCoreApplication::translate("zetty", "接受并继续"), this);
    acceptButton->setProperty("role", "primary");
    acceptButton->setDefault(true);
    footerLayout()->addStretch(1);
    footerLayout()->addWidget(rejectButton);
    footerLayout()->addWidget(acceptButton);
    connect(rejectButton, &QPushButton::clicked, this, [this]() {
        response_.accepted = false;
        QDialog::reject();
    });
    connect(acceptButton, &QPushButton::clicked, this, [this, remember]() {
        response_.accepted = true;
        response_.remember = remember->isChecked();
        QDialog::accept();
    });
    setFixedWidth(580);
}

VaultPasswordDialog::VaultPasswordDialog(Mode mode, CredentialVault *vault, QWidget *parent)
    : ZDialog(mode == Mode::Create
                  ? QCoreApplication::translate("zetty", "创建密码保险库")
                  : (mode == Mode::Unlock
                         ? QCoreApplication::translate("zetty", "解锁密码保险库")
                         : (mode == Mode::Upgrade
                                ? QCoreApplication::translate("zetty", "升级保险库加密格式")
                                : QCoreApplication::translate("zetty", "修改主密码"))),
              parent)
    , mode_(mode)
    , vault_(vault)
{
    error_ = new QLabel(this);
    styleDialogError(error_);
    bodyLayout()->addWidget(error_);

    auto *heading = new QLabel(this);
    heading->setFont(uiFont(17, QFont::DemiBold));
    if (mode_ == Mode::Create)
        heading->setText(QCoreApplication::translate("zetty", "设置主密码"));
    else if (mode_ == Mode::Unlock)
        heading->setText(QCoreApplication::translate("zetty", "解锁保险库"));
    else if (mode_ == Mode::Upgrade)
        heading->setText(QCoreApplication::translate("zetty", "升级到 v3 信封加密"));
    else
        heading->setText(QCoreApplication::translate("zetty", "更换主密码"));
    bodyLayout()->addWidget(heading);

    auto *hint = hintLabel(
        mode_ == Mode::Create
            ? QCoreApplication::translate("zetty", "主密码用于加密本机 SSH 凭据。Zetty 使用 scrypt + AES-256-GCM "
                             "逐条加密保存，不保存主密码，忘记后将无法恢复凭据。")
            : (mode_ == Mode::Unlock
                   ? QCoreApplication::translate("zetty", "输入主密码以解密本机的 SSH 凭据。")
                   : (mode_ == Mode::Upgrade
                          ? QCoreApplication::translate("zetty", "输入当前主密码以升级为 v3 信封加密（scrypt + 逐条目 AES-256-GCM）。"
                                           "升级前会自动保留一份 0600 权限的 v2.bak 备份。")
                          : QCoreApplication::translate("zetty", "验证当前主密码后设置新主密码。v3 保险库仅重新封装数据密钥，瞬间完成。"))),
        this);
    bodyLayout()->addWidget(hint);

    auto *formWidget = new QWidget(this);
    auto *form = new QGridLayout(formWidget);
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);
    form->setColumnStretch(1, 1);

    int row = 0;
    if (mode_ == Mode::Change) {
        currentPassword_ = new QLineEdit(formWidget);
        currentPassword_->setObjectName(QStringLiteral("vaultCurrentPassword"));
        currentPassword_->setEchoMode(QLineEdit::Password);
        currentPassword_->setMaxLength(1024);
        currentPassword_->setPlaceholderText(QCoreApplication::translate("zetty", "当前主密码"));
        addLabeledRow(form, row++, QCoreApplication::translate("zetty", "当前主密码"),
                      currentPassword_, formWidget);
    }

    password_ = new QLineEdit(formWidget);
    password_->setEchoMode(QLineEdit::Password);
    password_->setMaxLength(1024);
    password_->setPlaceholderText(
        (mode_ == Mode::Unlock || mode_ == Mode::Upgrade)
            ? QCoreApplication::translate("zetty", "当前主密码")
            : QCoreApplication::translate("zetty", "至少 8 个字符"));
    addLabeledRow(form, row++,
                  mode_ == Mode::Change
                      ? QCoreApplication::translate("zetty", "新主密码")
                      : (mode_ == Mode::Upgrade ? QCoreApplication::translate("zetty", "当前主密码")
                                                : QCoreApplication::translate("zetty", "主密码")),
                  password_, formWidget);
    if (mode_ == Mode::Create || mode_ == Mode::Change) {
        auto *strengthRow = new QWidget(formWidget);
        auto *strengthLayout = new QHBoxLayout(strengthRow);
        strengthLayout->setContentsMargins(0, 0, 0, 0);
        strengthLayout->setSpacing(8);
        strengthBar_ = new QProgressBar(strengthRow);
        strengthBar_->setObjectName(QStringLiteral("vaultStrengthBar"));
        strengthBar_->setRange(0, 4);
        strengthBar_->setValue(0);
        strengthBar_->setTextVisible(false);
        strengthBar_->setFixedHeight(6);
        strengthLabel_ = new QLabel(QCoreApplication::translate("zetty", "未输入"), strengthRow);
        strengthLabel_->setObjectName(QStringLiteral("vaultStrengthLabel"));
        strengthLabel_->setProperty("role", "hint");
        strengthLabel_->setMinimumWidth(48);
        strengthLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        strengthLayout->addWidget(strengthBar_, 1);
        strengthLayout->addWidget(strengthLabel_);
        form->addWidget(strengthRow, row++, 1);
        connect(password_, &QLineEdit::textChanged, this,
                &VaultPasswordDialog::updatePasswordStrength);

        confirm_ = new QLineEdit(formWidget);
        confirm_->setEchoMode(QLineEdit::Password);
        confirm_->setMaxLength(1024);
        confirm_->setPlaceholderText(QCoreApplication::translate("zetty", "再次输入主密码"));
        addLabeledRow(form, row++, QCoreApplication::translate("zetty", "确认主密码"), confirm_, formWidget);
        updatePasswordStrength();
    }
    bodyLayout()->addWidget(formWidget);
    bodyLayout()->addStretch(1);

    QPushButton *primary = addFooterButtons(
        this, mode_ == Mode::Create
                  ? QCoreApplication::translate("zetty", "创建并解锁")
                  : (mode_ == Mode::Unlock
                         ? QCoreApplication::translate("zetty", "解锁")
                         : (mode_ == Mode::Upgrade
                                ? QCoreApplication::translate("zetty", "验证并升级")
                                : QCoreApplication::translate("zetty", "修改并保存"))));
    connect(primary, &QPushButton::clicked, this, &VaultPasswordDialog::submit);
    setFixedWidth(500);
    if (currentPassword_)
        currentPassword_->setFocus();
    else
        password_->setFocus();
}

VaultPasswordDialog::~VaultPasswordDialog()
{
    if (currentPassword_)
        currentPassword_->clear();
    if (password_)
        password_->clear();
    if (confirm_)
        confirm_->clear();
}

void VaultPasswordDialog::setError(const QString &message)
{
    error_->setText(message);
    error_->setVisible(!message.isEmpty());
}

void VaultPasswordDialog::updatePasswordStrength()
{
    if (!strengthBar_ || !strengthLabel_ || !password_)
        return;
    const QString text = password_->text();
    if (text.isEmpty()) {
        strengthBar_->setValue(0);
        strengthLabel_->setText(QCoreApplication::translate("zetty", "未输入"));
        strengthBar_->setStyleSheet(QString());
        return;
    }
    const int score = qBound(0, vault_crypto::estimatePasswordStrength(text), 4);
    strengthBar_->setValue(score == 0 ? 1 : score);
    QString labelText;
    QString chunkColor;
    switch (score) {
    case 0:
    case 1:
        labelText = score == 0 ? QCoreApplication::translate("zetty", "过短") : QCoreApplication::translate("zetty", "弱");
        chunkColor = QStringLiteral("#d9534f");
        break;
    case 2:
        labelText = QCoreApplication::translate("zetty", "一般");
        chunkColor = QStringLiteral("#f0ad4e");
        break;
    case 3:
        labelText = QCoreApplication::translate("zetty", "良好");
        chunkColor = QStringLiteral("#5bc0de");
        break;
    default:
        labelText = QCoreApplication::translate("zetty", "强");
        chunkColor = QStringLiteral("#5cb85c");
        break;
    }
    strengthLabel_->setText(labelText);
    strengthBar_->setStyleSheet(
        QStringLiteral("QProgressBar { border: none; border-radius: 3px;"
                       " background: rgba(128,128,128,0.22); }"
                       "QProgressBar::chunk { border-radius: 3px; background: %1; }")
            .arg(chunkColor));
}

void VaultPasswordDialog::submit()
{
    if (!vault_ || !password_) {
        setError(QCoreApplication::translate("zetty", "密码保险库不可用。"));
        return;
    }
    QString password = password_->text();
    StringCleanser passwordCleanser(&password);
    if (mode_ == Mode::Unlock || mode_ == Mode::Upgrade) {
        if (password.isEmpty()) {
            setError(QCoreApplication::translate("zetty", "请输入主密码。"));
            password_->setFocus();
            return;
        }
        QString error;
        const bool ok = mode_ == Mode::Unlock
            ? vault_->unlock(password, &error)
            : vault_->upgradeToV3(password, &error);
        if (!ok) {
            setError(error.isEmpty() ? QCoreApplication::translate("zetty", "主密码错误或保险库已损坏") : error);
            password_->selectAll();
            password_->setFocus();
            return;
        }
        password_->clear();
        accept();
        return;
    }
    QString currentPassword;
    StringCleanser currentCleanser(&currentPassword);
    if (mode_ == Mode::Change) {
        currentPassword = currentPassword_ ? currentPassword_->text() : QString();
        if (currentPassword.isEmpty()) {
            setError(QCoreApplication::translate("zetty", "请输入当前主密码。"));
            if (currentPassword_)
                currentPassword_->setFocus();
            return;
        }
    }
    if (password.size() < CredentialVault::minimumMasterPasswordLength()) {
        setError(QCoreApplication::translate("zetty", "主密码至少需要 %1 个字符。")
                     .arg(CredentialVault::minimumMasterPasswordLength()));
        password_->setFocus();
        return;
    }
    QString confirm;
    if (confirm_) {
        confirm = confirm_->text();
        StringCleanser confirmCleanser(&confirm);
        if (confirm != password) {
            setError(QCoreApplication::translate("zetty", "两次输入的主密码不一致。"));
            confirm_->selectAll();
            confirm_->setFocus();
            return;
        }
    } else {
        setError(QCoreApplication::translate("zetty", "请确认主密码。"));
        return;
    }
    QString error;
    if (mode_ == Mode::Create) {
        if (!vault_->create(password, &error)) {
            setError(error);
            return;
        }
    } else {
        if (!vault_->changeMasterPassword(currentPassword, password, &error)) {
            setError(error);
            if (error.contains(QCoreApplication::translate("zetty", "当前主密码")) && currentPassword_) {
                currentPassword_->selectAll();
                currentPassword_->setFocus();
            }
            return;
        }
    }
    if (currentPassword_)
        currentPassword_->clear();
    password_->clear();
    confirm_->clear();
    accept();
}

QuickConnectDialog::QuickConnectDialog(QWidget *parent)
    : ZDialog(QCoreApplication::translate("zetty", "快速连接"), parent)
{
    setObjectName(QStringLiteral("quickConnectDialog"));
    setMinimumWidth(480);
    bodyLayout()->addWidget(hintLabel(
        QCoreApplication::translate("zetty", "输入 ssh 命令或 ssh:// 地址，仅本次连接有效，不会保存为 SSH 主机。"
                       "例如 ssh user@host、ssh user@host 'uname -a' 或 ssh://user@host:22。"),
        this));
    input_ = new QLineEdit(this);
    input_->setObjectName(QStringLiteral("quickConnectInput"));
    input_->setPlaceholderText(
        QCoreApplication::translate("zetty", "ssh user@host 或 ssh user@host 'uname -a'"));
    bodyLayout()->addWidget(input_);
    error_ = new QLabel(this);
    error_->setObjectName(QStringLiteral("quickConnectError"));
    error_->setProperty("role", QStringLiteral("danger"));
    error_->setWordWrap(true);
    error_->hide();
    bodyLayout()->addWidget(error_);
    bodyLayout()->addStretch(1);

    QPushButton *primary = addFooterButtons(this, QCoreApplication::translate("zetty", "连接"));
    connect(primary, &QPushButton::clicked, this, &QuickConnectDialog::submit);
    connect(input_, &QLineEdit::returnPressed, this, &QuickConnectDialog::submit);
}

void QuickConnectDialog::submit()
{
    const SshQuickConnectResult result = parseSshQuickConnect(input_->text());
    if (!result.ok) {
        error_->setText(result.error);
        error_->setVisible(true);
        input_->setFocus();
        return;
    }
    profile_ = result.profile;
    accept();
}

SshConfigImportDialog::SshConfigImportDialog(const QVector<SshConfigAliasInfo> &aliases,
                                             const QStringList &files, QWidget *parent)
    : ZDialog(QCoreApplication::translate("zetty", "从 SSH 配置导入"), parent)
    , aliases_(aliases)
{
    setObjectName(QStringLiteral("sshConfigImportDialog"));
    setMinimumWidth(560);
    bodyLayout()->addWidget(hintLabel(
        QCoreApplication::translate("zetty", "发现 %1 个 Host 别名。导入后会在“SSH 配置”分组中显示；连接时继续使用系统 ssh "
                       "配置中的 HostName、User、Port、IdentityFile 和 ProxyJump 等设置。")
            .arg(aliases_.size()),
        this));
    if (!files.isEmpty()) {
        QLabel *source = hintLabel(
            files.size() == 1
                ? QCoreApplication::translate("zetty", "来源：%1").arg(files.first())
                : QCoreApplication::translate("zetty", "来源：%1 个配置文件").arg(files.size()),
            this);
        source->setToolTip(files.join(QLatin1Char('\n')));
        bodyLayout()->addWidget(source);
    }

    selectAll_ = new QCheckBox(QCoreApplication::translate("zetty", "全选"), this);
    selectAll_->setChecked(true);
    bodyLayout()->addWidget(selectAll_);

    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("sshConfigAliasList"));
    list_->setSelectionMode(QAbstractItemView::NoSelection);
    list_->setMinimumHeight(260);
    for (const SshConfigAliasInfo &alias : aliases_) {
        auto *item = new QListWidgetItem(alias.alias, list_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
        item->setToolTip(alias.sourceFile);
        item->setData(Qt::UserRole, alias.alias);
    }
    bodyLayout()->addWidget(list_, 1);

    importButton_ = addFooterButtons(this, QCoreApplication::translate("zetty", "导入选中"));
    connect(importButton_, &QPushButton::clicked, this, &QDialog::accept);
    connect(selectAll_, &QCheckBox::toggled, this, [this](bool checked) {
        const QSignalBlocker blocker(list_);
        for (int i = 0; i < list_->count(); ++i)
            list_->item(i)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        updateImportState();
    });
    connect(list_, &QListWidget::itemChanged, this,
            [this](QListWidgetItem *) { updateImportState(); });
    updateImportState();
}

QStringList SshConfigImportDialog::selectedAliases() const
{
    QStringList selected;
    if (!list_)
        return selected;
    for (int i = 0; i < list_->count(); ++i) {
        const QListWidgetItem *item = list_->item(i);
        if (item && item->checkState() == Qt::Checked)
            selected.append(item->data(Qt::UserRole).toString());
    }
    return selected;
}

void SshConfigImportDialog::updateImportState()
{
    if (!list_ || !selectAll_ || !importButton_)
        return;
    int checked = 0;
    for (int i = 0; i < list_->count(); ++i) {
        if (list_->item(i)->checkState() == Qt::Checked)
            ++checked;
    }
    {
        const QSignalBlocker blocker(selectAll_);
        selectAll_->setChecked(checked == list_->count() && checked > 0);
    }
    importButton_->setEnabled(checked > 0);
}

} // namespace zetty
