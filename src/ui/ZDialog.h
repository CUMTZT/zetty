#pragma once

#include <QDialog>
#include <QPointer>
#include <QCoreApplication>

class QHBoxLayout;
class QVBoxLayout;

namespace zetty {

class DialogHeader;

/// Base class for zetty's modern frameless dialogs. It provides a draggable
/// header with a close button, a body layout and a footer layout for actions.
class ZDialog : public QDialog {
    Q_OBJECT

public:
    explicit ZDialog(const QString &title, QWidget *parent = nullptr);

    QVBoxLayout *bodyLayout() const { return bodyLayout_; }
    QHBoxLayout *footerLayout() const { return footerLayout_; }
    void setDialogTitle(const QString &title);
    /// Non-owning window used only to position the dialog.  Use this for
    /// stack-allocated top-level dialogs instead of installing a Qt parent,
    /// which could delete the stack object if the parent dies during exec().
    void setCenterAnchor(QWidget *anchor) { centerAnchor_ = anchor; }

    /// App-styled replacements for QMessageBox so dialogs share the same
    /// header, close button and button styling on every platform.
    static bool confirm(QWidget *parent, const QString &title, const QString &message,
                        const QString &acceptText = QCoreApplication::translate("zetty", "确定"));
    static void information(QWidget *parent, const QString &title, const QString &message);
    static void warning(QWidget *parent, const QString &title, const QString &message);
    static void about(QWidget *parent, const QString &title, const QString &message);

protected:
    void showEvent(QShowEvent *event) override;

private:
    QWidget *frame_ = nullptr;
    DialogHeader *header_ = nullptr;
    QVBoxLayout *bodyLayout_ = nullptr;
    QHBoxLayout *footerLayout_ = nullptr;
    QPointer<QWidget> centerAnchor_;
    bool centered_ = false;
};

} // namespace zetty
