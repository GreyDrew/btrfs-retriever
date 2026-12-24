#include "recovery_results_dialog.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QTableView>
#include <QTextStream>
#include <QUrl>
#include <QVBoxLayout>

#include "../theme.hpp"

namespace {

constexpr int kSortRole = Qt::UserRole + 1;
enum Column { ColTier, ColPath, ColKind, ColSize, ColModified, ColSource, ColGen, ColSaved, ColCount };

QString humanSize(quint64 bytes) {
    static const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = static_cast<double>(bytes);
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; ++u; }
    return u == 0 ? QStringLiteral("%1 B").arg(bytes) : QStringLiteral("%1 %2").arg(v, 0, 'f', v < 10 ? 1 : 0).arg(QLatin1String(units[u]));
}

QString toneForTier(const QString &tier) {
    if (tier == QLatin1String("T1") || tier == QLatin1String("T2")) return QStringLiteral("success");
    if (tier == QLatin1String("T3") || tier == QLatin1String("T4")) return QStringLiteral("warning");
    return QStringLiteral("error");
}

QString csv(const QString &text) {
    QString q = text;
    q.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + q + QLatin1Char('"');
}

// Tier and kind are exact matches; the text box searches path, source and saved name.
class ResultsFilter : public QSortFilterProxyModel {
public:
    QString tier, kind;
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override {
        const auto *m = sourceModel();
        if (!tier.isEmpty() && m->index(row, ColTier, parent).data().toString() != tier) return false;
        if (!kind.isEmpty() && m->index(row, ColKind, parent).data(kSortRole).toString() != kind) return false;
        return QSortFilterProxyModel::filterAcceptsRow(row, parent);
    }
    void refresh() { invalidate(); }
};

}  // namespace

RecoveryResultsDialog::RecoveryResultsDialog(const bfr::gui::RecoverySummary &summary, const QString &runDirectory,
                                             QWidget *parent)
    : QDialog(parent), summary_(summary), run_dir_(runDirectory) {
    setWindowTitle(tr("Recovered files"));
    resize(1040, 560);

    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(10);

    // Outcome of the run in one line.
    {
        QStringList parts;
        parts << tr("%1 extracted").arg(summary_.extracted) << tr("%1 skipped").arg(summary_.skipped)
              << tr("%1 failed").arg(summary_.failed);
        if (summary_.filtered_out > 0) parts << tr("%1 hidden by filters").arg(summary_.filtered_out);
        if (!summary_.complete) parts << tr("run incomplete, see the log");
        auto *outcome = new QLabel(parts.join(QStringLiteral("  ·  ")), this);
        outcome->setProperty("tone", QStringLiteral("muted"));
        layout->addWidget(outcome);
    }

    // Tier tally: one line, colour-coded.
    auto *tally = new QHBoxLayout();
    for (int i = 0; i < 5; ++i) {
        auto *chip = new QLabel(QStringLiteral("T%1  %2").arg(i + 1).arg(summary_.tier_counts[i]), this);
        chip->setObjectName("badgeText");
        chip->setToolTip(tr("Evidence tier %1").arg(i + 1));
        chip->setProperty("tone", toneForTier(QStringLiteral("T%1").arg(i + 1)));
        tally->addWidget(chip);
    }
    tally->addStretch();
    count_label_ = new QLabel(this);
    count_label_->setProperty("tone", QStringLiteral("muted"));
    tally->addWidget(count_label_);
    layout->addLayout(tally);

    // Filters
    auto *filters = new QHBoxLayout();
    text_filter_ = new QLineEdit(this);
    text_filter_->setPlaceholderText(tr("Filter"));
    text_filter_->setClearButtonEnabled(true);
    tier_filter_ = new QComboBox(this);
    tier_filter_->addItem(tr("All tiers"), QString());
    for (const char *t : {"T1", "T2", "T3", "T4", "T5"}) tier_filter_->addItem(QString::fromLatin1(t), QString::fromLatin1(t));
    kind_filter_ = new QComboBox(this);
    kind_filter_->addItem(tr("All kinds"), QString());
    kind_filter_->addItem(tr("Deleted"), QStringLiteral("deleted"));
    kind_filter_->addItem(tr("Older versions"), QStringLiteral("previous_version"));
    auto *exportButton = new QPushButton(tr("Export CSV"), this);
    filters->addWidget(text_filter_, 1);
    filters->addWidget(tier_filter_);
    filters->addWidget(kind_filter_);
    filters->addWidget(exportButton);
    layout->addLayout(filters);

    buildModel();
    auto *proxy = new ResultsFilter();
    proxy->setParent(this);
    proxy->setSourceModel(model_);
    proxy->setSortRole(kSortRole);
    proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    proxy->setFilterKeyColumn(-1);
    proxy_ = proxy;

    table_ = new QTableView(this);
    table_->setModel(proxy_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->setShowGrid(false);
    table_->setSortingEnabled(true);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(30);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table_->horizontalHeader()->setSectionResizeMode(ColPath, QHeaderView::Stretch);
    table_->horizontalHeader()->setStretchLastSection(false);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_->setColumnWidth(ColTier, 56);
    table_->setColumnWidth(ColKind, 110);
    table_->setColumnWidth(ColSize, 84);
    table_->setColumnWidth(ColModified, 138);
    table_->setColumnWidth(ColSource, 100);
    table_->setColumnWidth(ColGen, 80);
    table_->setColumnWidth(ColSaved, 70);
    table_->sortByColumn(ColTier, Qt::AscendingOrder);
    layout->addWidget(table_, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    connect(text_filter_, &QLineEdit::textChanged, this, &RecoveryResultsDialog::applyFilters);
    connect(tier_filter_, &QComboBox::currentIndexChanged, this, &RecoveryResultsDialog::applyFilters);
    connect(kind_filter_, &QComboBox::currentIndexChanged, this, &RecoveryResultsDialog::applyFilters);
    connect(exportButton, &QPushButton::clicked, this, &RecoveryResultsDialog::exportCsv);
    connect(table_, &QTableView::customContextMenuRequested, this, &RecoveryResultsDialog::showContextMenu);
    connect(table_, &QTableView::doubleClicked, this, [this](const QModelIndex &index) {
        const QString path = savedPathFor(proxy_->mapToSource(index).row());
        if (!path.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    });
    applyFilters();
    theme::fadeIn(this);
}

void RecoveryResultsDialog::buildModel() {
    model_ = new QStandardItemModel(0, ColCount, this);
    model_->setHorizontalHeaderLabels({tr("Tier"), tr("Path"), tr("Kind"), tr("Size"), tr("Modified"),
                                       tr("Source"), tr("Generation"), tr("Saved")});
    for (const auto &f : summary_.files) {
        const QString tier = QString::fromStdString(f.tier);
        QList<QStandardItem *> row;
        for (int c = 0; c < ColCount; ++c) row << new QStandardItem();

        row[ColTier]->setText(tier);
        row[ColTier]->setData(tier, kSortRole);
        row[ColTier]->setForeground(QColor(theme::toneColor(toneForTier(tier))));
        QFont bold = row[ColTier]->font();
        bold.setBold(true);
        row[ColTier]->setFont(bold);

        const QString path = QString::fromStdString(f.path);
        row[ColPath]->setText(path);
        row[ColPath]->setData(path.toLower(), kSortRole);
        row[ColPath]->setToolTip(QString::fromStdString(f.notes));

        const QString kind = QString::fromStdString(f.kind);
        row[ColKind]->setText(kind == QLatin1String("deleted") ? tr("Deleted") : tr("Older version"));
        row[ColKind]->setData(kind, kSortRole);

        row[ColSize]->setText(humanSize(f.size));
        row[ColSize]->setData(static_cast<qulonglong>(f.size), kSortRole);
        row[ColSize]->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        row[ColModified]->setText(f.mtime == 0 ? QStringLiteral("-")
                                               : QDateTime::fromSecsSinceEpoch(static_cast<qint64>(f.mtime)).toUTC()
                                                     .toString(QStringLiteral("yyyy-MM-dd HH:mm")));
        row[ColModified]->setData(static_cast<qulonglong>(f.mtime), kSortRole);

        row[ColSource]->setText(QString::fromStdString(f.source));
        row[ColSource]->setData(QString::fromStdString(f.source), kSortRole);
        row[ColGen]->setText(QString::number(f.generation));
        row[ColGen]->setData(static_cast<qulonglong>(f.generation), kSortRole);
        row[ColGen]->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        const bool saved = !f.output.empty();
        row[ColSaved]->setText(saved ? tr("Yes") : tr("No"));
        row[ColSaved]->setData(saved ? 1 : 0, kSortRole);
        row[ColSaved]->setToolTip(QString::fromStdString(f.output));
        model_->appendRow(row);
    }
}

void RecoveryResultsDialog::applyFilters() {
    auto *proxy = static_cast<ResultsFilter *>(proxy_);
    proxy->tier = tier_filter_->currentData().toString();
    proxy->kind = kind_filter_->currentData().toString();
    proxy->setFilterFixedString(text_filter_->text());
    proxy->refresh();
    count_label_->setText(tr("%1 of %2").arg(proxy_->rowCount()).arg(model_->rowCount()));
}

QString RecoveryResultsDialog::savedPathFor(int sourceRow) const {
    if (sourceRow < 0 || sourceRow >= static_cast<int>(summary_.files.size())) return {};
    const QString out = QString::fromStdString(summary_.files[static_cast<std::size_t>(sourceRow)].output);
    if (out.isEmpty()) return {};
    return QDir::isAbsolutePath(out) ? out : QDir(run_dir_).filePath(out);
}

QString RecoveryResultsDialog::selectedPath() const {
    const auto rows = table_->selectionModel()->selectedRows(ColPath);
    return rows.isEmpty() ? QString() : rows.first().data().toString();
}

void RecoveryResultsDialog::showContextMenu(const QPoint &pos) {
    const QModelIndex index = table_->indexAt(pos);
    if (!index.isValid()) return;
    const int srcRow = proxy_->mapToSource(index).row();
    const QString saved = savedPathFor(srcRow);
    QMenu menu(this);
    menu.addAction(tr("Copy path"), this, [this]() { QApplication::clipboard()->setText(selectedPath()); });
    if (!saved.isEmpty() && QFileInfo::exists(saved)) {
        menu.addAction(tr("Open file"), this, [saved]() { QDesktopServices::openUrl(QUrl::fromLocalFile(saved)); });
        menu.addAction(tr("Open folder"), this, [saved]() {
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(saved).absolutePath()));
        });
    }
    menu.exec(table_->viewport()->mapToGlobal(pos));
}

void RecoveryResultsDialog::exportCsv() {
    const QString name = QFileDialog::getSaveFileName(this, tr("Export CSV"), QDir(run_dir_).filePath("recovered_files.csv"),
                                                      tr("CSV (*.csv)"));
    if (name.isEmpty()) return;
    QFile file(name);
    if (!file.open(QFile::WriteOnly | QFile::Truncate | QFile::Text)) {
        QMessageBox::warning(this, tr("Export CSV"), file.errorString());
        return;
    }
    QTextStream out(&file);
    out << "tier,path,kind,size,modified_utc,source,generation,saved_as\n";
    for (int r = 0; r < proxy_->rowCount(); ++r) {  // what is shown, in the order shown
        const int src = proxy_->mapToSource(proxy_->index(r, 0)).row();
        const auto &f = summary_.files[static_cast<std::size_t>(src)];
        out << csv(QString::fromStdString(f.tier)) << ',' << csv(QString::fromStdString(f.path)) << ','
            << csv(QString::fromStdString(f.kind)) << ',' << f.size << ','
            << (f.mtime == 0 ? QString() : QDateTime::fromSecsSinceEpoch(static_cast<qint64>(f.mtime)).toUTC().toString(Qt::ISODate))
            << ',' << csv(QString::fromStdString(f.source)) << ',' << f.generation << ','
            << csv(QString::fromStdString(f.output)) << '\n';
    }
}
