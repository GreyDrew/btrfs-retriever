#pragma once

#include <QWidget>

class QFrame;
class QLabel;
class QProgressBar;
class QPushButton;
class QTimer;

// Centred "working" panel over the whole window: spinner, a line of status, a percentage
// when the engine knows the total (otherwise an indeterminate bar) and a Cancel button.
class BusyOverlay : public QWidget {
    Q_OBJECT
public:
    explicit BusyOverlay(QWidget *parent);

    void start(const QString &title);
    void setProgress(const QString &detail, double percent);  // percent < 0 = unknown
    void stop();

signals:
    void cancelRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    class Spinner;
    void fitToParent();

    QFrame *panel_ = nullptr;
    Spinner *spinner_ = nullptr;
    QLabel *title_ = nullptr;
    QLabel *detail_ = nullptr;
    QProgressBar *bar_ = nullptr;
    QPushButton *cancel_ = nullptr;
};
