#include "welcome_page.hpp"

#include <QDateTime>
#include <functional>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QPixmap>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>

#include "../branding.hpp"

namespace {

class RunCard : public QFrame {
public:
    RunCard(const QString &dir, std::function<void(const QString &)> onClick, QWidget *parent)
        : QFrame(parent), dir_(dir), on_click_(std::move(onClick)) {
        setObjectName("card");
        setCursor(Qt::PointingHandCursor);
        setToolTip(dir);
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(16, 12, 16, 12);
        v->setSpacing(2);
        auto *title = new QLabel(QFileInfo(dir).fileName(), this);
        title->setObjectName("cardTitle");
        const QFileInfo manifest(dir + "/manifest.txt");
        auto *sub = new QLabel(QObject::tr("%1  ·  %2")
                                   .arg(manifest.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm")), dir), this);
        sub->setObjectName("cardSub");
        v->addWidget(title);
        v->addWidget(sub);
    }

protected:
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && on_click_) on_click_(dir_);
        QFrame::mouseReleaseEvent(e);
    }

private:
    QString dir_;
    std::function<void(const QString &)> on_click_;
};

}  // namespace

WelcomePage::WelcomePage(QWidget *parent) : QWidget(parent) {
    auto *outer = new QVBoxLayout(this);
    outer->setAlignment(Qt::AlignCenter);

    auto *column = new QWidget(this);
    column->setMaximumWidth(620);
    auto *v = new QVBoxLayout(column);
    v->setSpacing(12);

    auto *logo = new QLabel(column);
    logo->setPixmap(QIcon(QStringLiteral(":/icons/icon.png")).pixmap(QSize(72, 72), devicePixelRatioF()));
    logo->setFixedSize(72, 72);
    logo->setScaledContents(true);
    v->addWidget(logo, 0, Qt::AlignHCenter);

    auto *title = new QLabel(QString::fromLatin1(branding::kProduct), column);
    title->setObjectName("welcomeTitle");
    auto *sub = new QLabel(QString::fromLatin1(branding::kTagline), column);
    sub->setObjectName("welcomeSub");
    sub->setWordWrap(true);
    v->addWidget(title);
    v->addWidget(sub);

    auto *buttons = new QHBoxLayout();
    auto *openImage = new QPushButton(tr("Open image"), column);
    openImage->setObjectName("primaryBtn");
    auto *openRun = new QPushButton(tr("Open run"), column);
    buttons->addWidget(openImage);
    buttons->addWidget(openRun);
    buttons->addStretch();
    v->addSpacing(8);
    v->addLayout(buttons);
    auto *hint = new QLabel(tr("or drop an image or run folder here"), column);
    hint->setObjectName("welcomeSub");
    v->addWidget(hint);

    recent_box_ = new QWidget(column);
    recent_layout_ = new QVBoxLayout(recent_box_);
    recent_layout_->setContentsMargins(0, 12, 0, 0);
    recent_layout_->setSpacing(8);
    v->addWidget(recent_box_);

    outer->addWidget(column, 0, Qt::AlignHCenter);

    connect(openImage, &QPushButton::clicked, this, &WelcomePage::openImageRequested);
    connect(openRun, &QPushButton::clicked, this, &WelcomePage::openRunRequested);
}

void WelcomePage::setRecentRuns(const QStringList &runs) {
    while (QLayoutItem *item = recent_layout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    recent_box_->setVisible(!runs.isEmpty());
    if (runs.isEmpty()) return;
    auto *label = new QLabel(tr("Recent runs"), recent_box_);
    label->setObjectName("welcomeSub");
    recent_layout_->addWidget(label);
    for (const QString &dir : runs) {
        recent_layout_->addWidget(new RunCard(dir, [this](const QString &d) { emit recentRunRequested(d); }, recent_box_));
    }
}
