#pragma once

#include "core/Models.h"
#include "ui/ZDialog.h"

namespace zerminal {

/// Small per-pane temporary proxy editor used when reopening a local/SSH pane
/// through an unsaved proxy override.  Keeps the dialog independent from
/// MainWindow and shares validation with the persisted profile editor.
class TemporaryProxyDialog : public ZDialog {
    Q_OBJECT

public:
    TemporaryProxyDialog(bool local, const ProxyConfig &initial,
                         QWidget *parent = nullptr);

    ProxyConfig proxy() const { return result_; }

private:
    bool local_ = false;
    ProxyConfig result_;
};

} // namespace zerminal
