#pragma once

#include "core/Models.h"
#include "ui/ZDialog.h"

#include <QPointer>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QSpinBox;
class QVBoxLayout;

namespace zerminal {

class SshTunnelManager;

/// Editor for one local (-L), remote (-R) or dynamic SOCKS (-D) tunnel.
class TunnelEditorDialog : public ZDialog {
    Q_OBJECT

public:
    TunnelEditorDialog(const SshTunnel &tunnel, const QVector<SshProfile> &profiles,
                       QWidget *parent = nullptr);
    SshTunnel tunnel() const { return result_; }

private:
    void updateTypeUi();
    void submit();

    SshTunnel result_;
    QComboBox *profileCombo_ = nullptr;
    QComboBox *typeCombo_ = nullptr;
    QLineEdit *nameEdit_ = nullptr;
    QLineEdit *listenAddressEdit_ = nullptr;
    QSpinBox *listenPortSpin_ = nullptr;
    QLineEdit *targetHostEdit_ = nullptr;
    QSpinBox *targetPortSpin_ = nullptr;
    QCheckBox *socksAuthCheck_ = nullptr;
    QLineEdit *socksUsernameEdit_ = nullptr;
    QLabel *socksAuthHint_ = nullptr;
    QLabel *socksUsernameLabel_ = nullptr;
    QCheckBox *autoStartCheck_ = nullptr;
    QLabel *listenAddressLabel_ = nullptr;
    QLabel *listenPortLabel_ = nullptr;
    QLabel *targetHostLabel_ = nullptr;
    QLabel *targetPortLabel_ = nullptr;
    QLabel *error_ = nullptr;
};

/// Lists configured tunnels and starts/stops their OpenSSH processes.
class TunnelManagerDialog : public ZDialog {
    Q_OBJECT

public:
    TunnelManagerDialog(AppConfigData *data, SshTunnelManager *manager,
                        std::function<void()> saveCallback, QWidget *parent = nullptr);
    TunnelManagerDialog(std::function<AppConfigData *()> dataProvider,
                        SshTunnelManager *manager,
                        std::function<void()> saveCallback, QWidget *parent = nullptr);
    void refresh();

private:
    AppConfigData *data() const
    {
        return dataProvider_ ? dataProvider_() : nullptr;
    }
    void rebuildTunnels();
    void addTunnel();
    void editTunnel(const QString &tunnelId);
    void deleteTunnel(const QString &tunnelId);
    void toggleTunnel(const QString &tunnelId);
    bool startTunnel(const SshTunnel &tunnel);
    QString profileName(const QString &profileId) const;

    std::function<AppConfigData *()> dataProvider_;
    QPointer<SshTunnelManager> manager_;
    std::function<void()> saveCallback_;
    QScrollArea *scroll_ = nullptr;
    QWidget *container_ = nullptr;
    QVBoxLayout *tunnelsLayout_ = nullptr;
};

} // namespace zerminal
