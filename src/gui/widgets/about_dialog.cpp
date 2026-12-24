#include "about_dialog.hpp"

#include <QApplication>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#ifdef BFR_UPDATE_CHECK
#include <QJsonDocument>
#include <QJsonObject>
#endif
#include <QLabel>
#include <QMessageBox>
#ifdef BFR_UPDATE_CHECK
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#endif
#include <QPixmap>
#include <QPushButton>
#include <QTextEdit>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#ifdef BFR_UPDATE_CHECK
#include <QVersionNumber>
#endif

#include "../branding.hpp"
#include "../theme.hpp"
#include "generated/license_embed.h"

namespace {

QLabel *label(const QString &text, QWidget *parent, const char *tone = nullptr, Qt::Alignment align = Qt::AlignCenter) {
    auto *l = new QLabel(text, parent);
    l->setAlignment(align);
    l->setWordWrap(true);
    if (tone) l->setProperty("tone", QString::fromLatin1(tone));
    return l;
}

// A link that opens in the system browser, coloured by the active theme.
QLabel *linkLabel(const QString &text, const QString &url, QWidget *parent) {
    auto *l = new QLabel(parent);
    l->setTextFormat(Qt::RichText);
    l->setText(QStringLiteral("<a href=\"%1\" style=\"color:%2; text-decoration:none;\">%3</a>")
                   .arg(url.toHtmlEscaped(), QString::fromLatin1(theme::current().accentFg), text.toHtmlEscaped()));
    l->setOpenExternalLinks(true);
    l->setCursor(Qt::PointingHandCursor);
    l->setToolTip(url);
    return l;
}

QPushButton *linkButton(const QString &text, const QString &url, QWidget *parent) {
    auto *b = new QPushButton(text, parent);
    b->setObjectName("linkBtn");
    b->setCursor(Qt::PointingHandCursor);
    QObject::connect(b, &QPushButton::clicked, b, [url]() { QDesktopServices::openUrl(QUrl(url)); });
    return b;
}

#ifdef BFR_UPDATE_CHECK
QVersionNumber parseVersion(QString text) {
    if (text.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) text.remove(0, 1);
    return QVersionNumber::fromString(text);
}
#endif

QPixmap appIcon(int size, qreal dpr) {
    QPixmap pm = QIcon(QStringLiteral(":/icons/icon.png")).pixmap(QSize(size, size), dpr);
    if (pm.isNull()) pm = QPixmap(QStringLiteral(":/icons/icon-128.png"));
    return pm;
}

// A small dialog with a title, a content area and one Close button.
class SubDialog : public QDialog {
public:
    SubDialog(const QString &title, int width, QWidget *parent) : QDialog(parent) {
        setWindowTitle(title);
        setMinimumWidth(width);
        root_ = new QVBoxLayout(this);
        root_->setContentsMargins(24, 22, 24, 18);
        root_->setSpacing(12);
    }
    QVBoxLayout *content() const { return root_; }
    void addClose() {
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        root_->addWidget(buttons);
        theme::fadeIn(this);
    }
private:
    QVBoxLayout *root_ = nullptr;
};

#ifdef BFR_UPDATE_CHECK
// "Version X is available" with the release notes. Nothing is installed automatically:
// the button opens the release page.
class UpdateDialog : public QDialog {
public:
    UpdateDialog(const QString &tag, const QString &notes, const QString &url, QWidget *parent) : QDialog(parent) {
        setWindowTitle(tr("Update available"));
        resize(460, 400);
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(24, 22, 24, 18);
        v->setSpacing(10);
        auto *title = new QLabel(tr("Version %1 is available").arg(tag), this);
        title->setObjectName("aboutTitle");
        title->setAlignment(Qt::AlignCenter);
        v->addWidget(title);
        v->addWidget(label(tr("You have %1.").arg(QApplication::applicationVersion()), this, "muted"));
        auto *view = new QTextEdit(this);
        view->setObjectName("notesView");
        view->setReadOnly(true);
        view->setMarkdown(notes.trimmed().isEmpty() ? tr("No changelog was published with this release.") : notes);
        v->addWidget(view, 1);
        auto *buttons = new QDialogButtonBox(this);
        auto *get = buttons->addButton(tr("Download"), QDialogButtonBox::AcceptRole);
        get->setObjectName("primaryBtn");
        buttons->addButton(tr("Later"), QDialogButtonBox::RejectRole);
        v->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, this, [this, url]() {
            QDesktopServices::openUrl(QUrl(url));
            accept();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        theme::fadeIn(this);
    }
};

// Installed version, one button, one status line.
class UpdatesDialog : public SubDialog {
public:
    UpdatesDialog(QWidget *parent, bool checkNow) : SubDialog(tr("Updates"), 360, parent) {
        auto *v = content();
        v->addWidget(label(tr("Installed version"), this, "muted"));
        auto *version = new QLabel(QApplication::applicationVersion(), this);
        version->setObjectName("aboutTitle");
        version->setAlignment(Qt::AlignCenter);
        v->addWidget(version);
        button_ = new QPushButton(tr("Check for updates"), this);
        button_->setObjectName("primaryBtn");
        v->addWidget(button_, 0, Qt::AlignHCenter);
        status_ = label(QString(), this, "muted");
        status_->setMinimumHeight(40);
        v->addWidget(status_);
        addClose();
        network_ = new QNetworkAccessManager(this);
        connect(button_, &QPushButton::clicked, this, [this]() { check(); });
        if (checkNow) QTimer::singleShot(0, this, [this]() { check(); });
    }

private:
    void check() {
        button_->setEnabled(false);
        status_->setText(tr("Checking…"));
        QNetworkRequest request{QUrl(QString::fromLatin1(branding::kLatestReleaseApi))};
        request.setHeader(QNetworkRequest::UserAgentHeader,
                          QStringLiteral("%1/%2").arg(QString::fromLatin1(branding::kProduct), QApplication::applicationVersion()));
        request.setRawHeader("Accept", "application/vnd.github+json");
        request.setTransferTimeout(8000);
        QNetworkReply *reply = network_->get(request);
        connect(reply, &QNetworkReply::finished, this, [this, reply]() {
            reply->deleteLater();
            button_->setEnabled(true);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status == 404) {
                status_->setText(tr("No release has been published yet."));
                return;
            }
            if (reply->error() != QNetworkReply::NoError) {
                status_->setText(tr("Could not check: %1").arg(reply->errorString()));
                return;
            }
            const QJsonObject json = QJsonDocument::fromJson(reply->readAll()).object();
            const QString tag = json.value(QStringLiteral("tag_name")).toString();
            const QVersionNumber latest = parseVersion(tag);
            if (tag.isEmpty() || latest.isNull()) {
                status_->setText(tr("The reply was not understood."));
                return;
            }
            if (QVersionNumber::compare(latest, parseVersion(QApplication::applicationVersion())) > 0) {
                status_->setText(tr("Version %1 is available.").arg(tag));
                QString url = json.value(QStringLiteral("html_url")).toString();
                if (url.isEmpty()) url = QString::fromLatin1(branding::kReleasesPage);
                UpdateDialog dialog(tag, json.value(QStringLiteral("body")).toString(), url, this);
                dialog.exec();
            } else {
                status_->setText(tr("You are up to date."));
            }
        });
    }

    QPushButton *button_ = nullptr;
    QLabel *status_ = nullptr;
    QNetworkAccessManager *network_ = nullptr;
};
#endif  // BFR_UPDATE_CHECK

}  // namespace

AboutDialog::AboutDialog(QWidget *parent, Tab initial, bool checkNow) : QDialog(parent) {
    setWindowTitle(tr("About %1").arg(QString::fromLatin1(branding::kProduct)));
    setMinimumWidth(440);
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(28, 26, 28, 20);
    root->setSpacing(6);

    // Header: icon, name, version, one-line description.
    auto *icon = new QLabel(this);
    icon->setPixmap(appIcon(88, devicePixelRatioF()));
    icon->setFixedSize(88, 88);
    icon->setScaledContents(true);
    root->addWidget(icon, 0, Qt::AlignHCenter);
    root->addSpacing(6);
    auto *name = new QLabel(QString::fromLatin1(branding::kProduct), this);
    name->setObjectName("aboutTitle");
    name->setAlignment(Qt::AlignCenter);
    root->addWidget(name);
    root->addWidget(label(tr("Version %1").arg(QApplication::applicationVersion()), this, "muted"));
    root->addSpacing(4);
    root->addWidget(label(QString::fromLatin1(branding::kTagline), this));
    root->addSpacing(10);

    // Facts card: label on the left, value on the right.
    auto *card = new QFrame(this);
    card->setObjectName("aboutCard");
    auto *grid = new QGridLayout(card);
    grid->setContentsMargins(16, 12, 16, 12);
    grid->setHorizontalSpacing(18);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(1, 1);
    int row = 0;
    const auto addRow = [&](const QString &key, QWidget *value) {
        auto *k = new QLabel(key, card);
        k->setProperty("tone", QStringLiteral("muted"));
        grid->addWidget(k, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
        value->setParent(card);
        grid->addWidget(value, row, 1, Qt::AlignRight | Qt::AlignVCenter);
        ++row;
    };
    addRow(tr("Website"), linkLabel(QString::fromLatin1(branding::kWebsite).remove(QStringLiteral("https://")),
                                    QString::fromLatin1(branding::kWebsite), card));
    addRow(tr("Source"), linkLabel(tr("GitHub"), QString::fromLatin1(branding::kRepository), card));
    addRow(tr("License"), new QLabel(tr("MIT"), card));
    addRow(tr("Author"), new QLabel(tr("Theophelus Chirambiwa, Midg.Inc Forensics"), card));
    addRow(tr("Built with"), new QLabel(tr("Qt %1").arg(QString::fromLatin1(QT_VERSION_STR)), card));
    root->addWidget(card);
    root->addSpacing(8);
    root->addWidget(label(QString::fromUtf8(branding::kCopyright), this, "muted"));
    root->addSpacing(8);

    // Buttons: sub-dialogs on the left, Close on the right.
    auto *buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    const auto add = [&](const QString &text, auto slot) {
        auto *b = new QPushButton(text, this);
        connect(b, &QPushButton::clicked, this, slot);
        buttons->addWidget(b);
    };
    add(tr("Credits"), [this]() { showCredits(); });
    add(tr("License"), [this]() { showLicense(); });
#ifdef BFR_UPDATE_CHECK
    add(tr("Updates"), [this]() { showUpdates(false); });
#endif
    add(tr("Support"), [this]() { openSupport(this); });
    buttons->addStretch();
    auto *close = new QPushButton(tr("Close"), this);
    close->setObjectName("primaryBtn");
    close->setDefault(true);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    buttons->addWidget(close);
    root->addLayout(buttons);

    theme::fadeIn(this);
    if (checkNow || initial != About) {
        QTimer::singleShot(0, this, [this, initial, checkNow]() {
            switch (initial) {
                case Credits: showCredits(); break;
                case License: showLicense(); break;
                case Support: openSupport(this); break;
#ifdef BFR_UPDATE_CHECK
                case Updates: showUpdates(checkNow); break;
                case About: if (checkNow) showUpdates(true); break;
#else
                case Updates:
                case About: Q_UNUSED(checkNow); break;
#endif
            }
        });
    }
}

void AboutDialog::showCredits() {
    SubDialog dialog(tr("Credits"), 380, this);
    auto *v = dialog.content();
    const auto section = [&](const QString &heading, const QString &text) {
        v->addWidget(label(heading, &dialog, "muted"));
        v->addWidget(label(text, &dialog));
        v->addSpacing(6);
    };
    section(tr("Created by"), tr("Theophelus Chirambiwa\nMidg.Inc Forensics"));
    section(tr("Thanks"), tr("Everyone who tested, reported bugs and contributed."));
    section(tr("Built with"), tr("Qt 6, OpenSSL and SQLite, and optionally zlib, zstd and LZO."));
    dialog.addClose();
    dialog.exec();
}

void AboutDialog::showLicense() {
    SubDialog dialog(tr("License"), 560, this);
    auto *view = new QTextEdit(&dialog);
    view->setObjectName("licenseView");
    view->setReadOnly(true);
    view->setPlainText(QString::fromUtf8(bfr::gui::kLicenseText).trimmed());
    view->setMinimumHeight(300);
    dialog.content()->addWidget(view, 1);
    dialog.addClose();
    dialog.exec();
}

void AboutDialog::showUpdates(bool checkNow) {
#ifdef BFR_UPDATE_CHECK
    UpdatesDialog dialog(this, checkNow);
    dialog.exec();
#else
    Q_UNUSED(checkNow);
#endif
}

void AboutDialog::openUpdates(QWidget *parent) {
#ifdef BFR_UPDATE_CHECK
    UpdatesDialog dialog(parent, /*checkNow=*/true);
    dialog.exec();
#else
    Q_UNUSED(parent);
#endif
}

void AboutDialog::openSupport(QWidget *parent) {
    SubDialog dialog(tr("Support"), 360, parent);
    auto *v = dialog.content();
    v->addWidget(label(tr("Btrfs Retriever is free to use."), &dialog));
    v->addWidget(label(tr("If it recovered something that mattered, you can support its development."), &dialog, "muted"));
    v->addSpacing(6);
    v->addWidget(linkButton(tr("Ko-fi"), QString::fromLatin1(branding::kKofi), &dialog), 0, Qt::AlignHCenter);
    v->addWidget(linkButton(tr("GitHub Sponsors"), QString::fromLatin1(branding::kSponsors), &dialog), 0, Qt::AlignHCenter);
    v->addWidget(linkButton(tr("Website"), QString::fromLatin1(branding::kWebsite), &dialog), 0, Qt::AlignHCenter);
    dialog.addClose();
    dialog.exec();
}
