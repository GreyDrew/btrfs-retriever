#include "busy_overlay.hpp"

#include <QEvent>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

class BusyOverlay::Spinner : public QWidget {
public:
    explicit Spinner(QWidget *parent) : QWidget(parent) {
        setFixedSize(44, 44);
        timer_.setInterval(30);
        connect(&timer_, &QTimer::timeout, this, [this]() { angle_ = (angle_ + 12) % 360; update(); });
    }
    void run(bool on) { on ? timer_.start() : timer_.stop(); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QPen track(palette().color(QPalette::Mid), 4);
        p.setPen(track);
        p.drawEllipse(rect().adjusted(5, 5, -5, -5));
        QPen arc(palette().color(QPalette::Highlight), 4, Qt::SolidLine, Qt::RoundCap);
        p.setPen(arc);
        p.drawArc(rect().adjusted(5, 5, -5, -5), -angle_ * 16, -100 * 16);
    }

private:
    QTimer timer_;
    int angle_ = 0;
};

BusyOverlay::BusyOverlay(QWidget *parent) : QWidget(parent) {
    setAttribute(Qt::WA_NoSystemBackground);
    hide();
    parent->installEventFilter(this);

    auto *outer = new QVBoxLayout(this);
    outer->setAlignment(Qt::AlignCenter);

    panel_ = new QFrame(this);
    panel_->setObjectName("overlayPanel");
    panel_->setMinimumWidth(340);
    auto *v = new QVBoxLayout(panel_);
    v->setContentsMargins(28, 24, 28, 20);
    v->setSpacing(10);
    v->setAlignment(Qt::AlignHCenter);

    spinner_ = new Spinner(panel_);
    v->addWidget(spinner_, 0, Qt::AlignHCenter);
    title_ = new QLabel(panel_);
    title_->setObjectName("overlayTitle");
    title_->setAlignment(Qt::AlignCenter);
    v->addWidget(title_);
    detail_ = new QLabel(panel_);
    detail_->setProperty("tone", QStringLiteral("muted"));
    detail_->setAlignment(Qt::AlignCenter);
    detail_->setWordWrap(true);
    detail_->setMaximumWidth(380);
    v->addWidget(detail_);
    bar_ = new QProgressBar(panel_);
    bar_->setTextVisible(true);
    v->addWidget(bar_);
    cancel_ = new QPushButton(tr("Cancel"), panel_);
    v->addWidget(cancel_, 0, Qt::AlignHCenter);
    outer->addWidget(panel_);

    connect(cancel_, &QPushButton::clicked, this, &BusyOverlay::cancelRequested);
}

void BusyOverlay::start(const QString &title) {
    title_->setText(title);
    detail_->clear();
    bar_->setRange(0, 0);  // indeterminate until a percentage arrives
    cancel_->setEnabled(true);
    fitToParent();
    show();
    raise();
    spinner_->run(true);
    auto *effect = new QGraphicsOpacityEffect(this);
    setGraphicsEffect(effect);
    auto *fade = new QPropertyAnimation(effect, "opacity", this);
    fade->setDuration(180);
    fade->setStartValue(0.0);
    fade->setEndValue(1.0);
    connect(fade, &QPropertyAnimation::finished, this, [this]() { setGraphicsEffect(nullptr); });
    fade->start(QAbstractAnimation::DeleteWhenStopped);
}

void BusyOverlay::setProgress(const QString &detail, double percent) {
    detail_->setText(detail);
    if (percent < 0.0) {
        bar_->setRange(0, 0);
    } else {
        bar_->setRange(0, 100);
        bar_->setValue(static_cast<int>(percent + 0.5));
        bar_->setFormat(QStringLiteral("%p%"));
    }
}

void BusyOverlay::stop() {
    spinner_->run(false);
    hide();
}

void BusyOverlay::fitToParent() {
    if (parentWidget()) setGeometry(parentWidget()->rect());
}

bool BusyOverlay::eventFilter(QObject *watched, QEvent *event) {
    if (watched == parentWidget() && event->type() == QEvent::Resize) fitToParent();
    return QWidget::eventFilter(watched, event);
}

void BusyOverlay::paintEvent(QPaintEvent *) {
    QPainter p(this);
    QColor veil = palette().color(QPalette::Window);
    veil.setAlpha(190);
    p.fillRect(rect(), veil);
}
