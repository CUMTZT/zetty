#pragma once

#include <QString>
#include <QWidget>

class QPushButton;

namespace zerminal {

/// Floating reconnect banner shown over the terminal when a session exits.
class PaneBanner : public QWidget {
public:
    explicit PaneBanner(QWidget *parent = nullptr);

    QPushButton *reconnectButton() const { return reconnect_; }
    QPushButton *closeButton() const { return close_; }
    void setMessage(const QString &message);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QPushButton *reconnect_ = nullptr;
    QPushButton *close_ = nullptr;
    QString message_;
};

} // namespace zerminal
