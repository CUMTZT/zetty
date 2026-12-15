#pragma once

#include <QDialog>

class QHBoxLayout;
class QVBoxLayout;

namespace zerminal {

class DialogHeader;

/// Base class for zerminal's modern frameless dialogs. It provides a draggable
/// header with a close button, a body layout and a footer layout for actions.
class ZDialog : public QDialog {
    Q_OBJECT

public:
    explicit ZDialog(const QString &title, QWidget *parent = nullptr);

    QVBoxLayout *bodyLayout() const { return bodyLayout_; }
    QHBoxLayout *footerLayout() const { return footerLayout_; }
    void setDialogTitle(const QString &title);

protected:
    void showEvent(QShowEvent *event) override;

private:
    QWidget *frame_ = nullptr;
    DialogHeader *header_ = nullptr;
    QVBoxLayout *bodyLayout_ = nullptr;
    QHBoxLayout *footerLayout_ = nullptr;
    bool centered_ = false;
};

} // namespace zerminal

