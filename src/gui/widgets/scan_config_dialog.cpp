/**
 * @file scan_config_dialog.cpp
 * @brief Scan / recover options. Two modes; only the options that apply to the mode are shown.
 */

#include "scan_config_dialog.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include "../theme.hpp"
#include <QLineEdit>
#include <QListWidget>
#include <QPropertyAnimation>
#include <QRegularExpression>
#include <QPushButton>
#include <QRadioButton>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

constexpr qulonglong kLatest = 0;  // stored in the generation combo for "newest"

std::vector<std::string> patternsOf(const QLineEdit *edit) {
    std::vector<std::string> out;
    for (const QString &part : edit->text().split(QRegularExpression(QStringLiteral("[;\\n]")))) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty()) out.push_back(trimmed.toStdString());
    }
    return out;
}

QPushButton *modeButton(const QString &text, const QString &tip, QWidget *parent) {
    auto *b = new QPushButton(text, parent);
    b->setCheckable(true);
    b->setAutoExclusive(true);
    b->setToolTip(tip);
    b->setCursor(Qt::PointingHandCursor);
    b->setMinimumHeight(34);
    return b;
}

}  // namespace

ScanConfigDialog::ScanConfigDialog(const std::vector<bfr::gui::BtrfsRootInfo> &roots, QWidget *parent)
    : QDialog(parent), roots_(roots) {
    setWindowTitle(tr("Start"));
    setMinimumWidth(560);
    buildUi();
    theme::fadeIn(this);
    fillRoots();
    onModeChanged();
}

void ScanConfigDialog::buildUi() {
    auto *main = new QVBoxLayout(this);
    main->setSpacing(12);

    // Mode
    auto *modes = new QHBoxLayout();
    modes->setSpacing(8);
    mode_browse_ = modeButton(tr("Browse files"), tr("List the files that exist now"), this);
    mode_recover_ = modeButton(tr("Recover deleted"), tr("Find and extract deleted or older files"), this);
    mode_browse_->setChecked(true);
    modes->addWidget(mode_browse_);
    modes->addWidget(mode_recover_);
    main->addLayout(modes);

    // Subvolume
    main->addWidget(new QLabel(tr("Subvolume"), this));
    root_list_ = new QListWidget(this);
    root_list_->setMinimumHeight(130);
    main->addWidget(root_list_);

    // Recover options
    recover_box_ = new QWidget(this);
    auto *rv = new QVBoxLayout(recover_box_);
    rv->setContentsMargins(0, 0, 0, 0);
    rv->setSpacing(8);

    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    kind_combo_ = new QComboBox(recover_box_);
    kind_combo_->addItem(tr("Deleted files"), QStringLiteral("deleted"));
    kind_combo_->addItem(tr("Older versions"), QStringLiteral("previous"));
    kind_combo_->addItem(tr("Both"), QStringLiteral("all"));
    form->addRow(tr("Find"), kind_combo_);

    tier_combo_ = new QComboBox(recover_box_);
    for (const char *tier : {"T1", "T2", "T3", "T4", "T5"}) tier_combo_->addItem(QString::fromLatin1(tier));
    tier_combo_->setCurrentText(QStringLiteral("T3"));
    tier_combo_->setToolTip(tr("Lowest evidence tier to keep. T1 = strongest."));
    form->addRow(tr("Min tier"), tier_combo_);

    include_edit_ = new QLineEdit(recover_box_);
    include_edit_->setPlaceholderText(tr("home/user; *.pdf"));
    include_edit_->setToolTip(tr("Only these paths. Separate with ;"));
    form->addRow(tr("Only"), include_edit_);
    exclude_edit_ = new QLineEdit(recover_box_);
    exclude_edit_->setPlaceholderText(tr("var/lib; *.cache"));
    exclude_edit_->setToolTip(tr("Skip these paths. Separate with ;"));
    form->addRow(tr("Skip"), exclude_edit_);
    rv->addLayout(form);

    check_backups_ = new QCheckBox(tr("Backup roots"), recover_box_);
    check_backups_->setToolTip(tr("Also read the older tree roots kept in the superblock"));
    check_backups_->setChecked(true);
    check_sweep_ = new QCheckBox(tr("Stale-leaf sweep"), recover_box_);
    check_sweep_->setToolTip(tr("Scan metadata for leftover leaves. Slower, finds more."));
    check_sweep_->setChecked(true);
    check_snapshots_ = new QCheckBox(tr("Snapshots"), recover_box_);
    check_snapshots_->setToolTip(tr("Also look in snapshots of this subvolume"));
    auto *sources = new QHBoxLayout();
    sources->addWidget(check_backups_);
    sources->addWidget(check_sweep_);
    sources->addWidget(check_snapshots_);
    sources->addStretch();
    rv->addLayout(sources);

    check_extract_ = new QCheckBox(tr("Save files"), recover_box_);
    check_extract_->setToolTip(tr("Off: only rate what can be recovered"));
    check_extract_->setChecked(true);
    output_edit_ = new QLineEdit(recover_box_);
    output_edit_->setPlaceholderText(tr("Run folder / recovered"));
    output_browse_ = new QPushButton(tr("Browse"), recover_box_);
    connect(output_browse_, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Save files to"), output_edit_->text());
        if (!dir.isEmpty()) output_edit_->setText(dir);
    });
    auto *save = new QHBoxLayout();
    save->addWidget(check_extract_);
    save->addWidget(output_edit_, 1);
    save->addWidget(output_browse_);
    rv->addLayout(save);
    connect(check_extract_, &QCheckBox::toggled, output_edit_, &QWidget::setEnabled);
    connect(check_extract_, &QCheckBox::toggled, output_browse_, &QWidget::setEnabled);
    main->addWidget(recover_box_);

    // Expert
    expert_toggle_ = new QToolButton(this);
    expert_toggle_->setObjectName("flatBtn");
    expert_toggle_->setText(tr("Expert"));
    expert_toggle_->setArrowType(Qt::RightArrow);
    expert_toggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    expert_toggle_->setCheckable(true);
    expert_toggle_->setCursor(Qt::PointingHandCursor);
    main->addWidget(expert_toggle_, 0, Qt::AlignLeft);

    expert_body_ = new QWidget(this);
    auto *ev = new QVBoxLayout(expert_body_);
    ev->setContentsMargins(0, 0, 0, 0);
    ev->setSpacing(8);

    generation_row_ = new QWidget(expert_body_);
    auto *gl = new QHBoxLayout(generation_row_);
    gl->setContentsMargins(0, 0, 0, 0);
    gl->addWidget(new QLabel(tr("Generation"), generation_row_));
    generation_combo_ = new QComboBox(generation_row_);
    generation_combo_->setToolTip(tr("Read the subvolume as it was at this generation"));
    gl->addWidget(generation_combo_, 1);
    ev->addWidget(generation_row_);

    browse_expert_ = new QWidget(expert_body_);
    auto *bl = new QVBoxLayout(browse_expert_);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(6);
    auto *hashRow = new QHBoxLayout();
    hashRow->addWidget(new QLabel(tr("Image hash"), browse_expert_));
    hash_quick_ = new QRadioButton(tr("Quick"), browse_expert_);
    hash_quick_->setToolTip(tr("Fingerprint of the start, middle and end"));
    hash_none_ = new QRadioButton(tr("None"), browse_expert_);
    hash_full_ = new QRadioButton(tr("Full"), browse_expert_);
    hash_full_->setToolTip(tr("SHA-256 of the whole image. Slow on large images."));
    hash_quick_->setChecked(true);
    hashRow->addWidget(hash_quick_);
    hashRow->addWidget(hash_none_);
    hashRow->addWidget(hash_full_);
    hashRow->addStretch();
    bl->addLayout(hashRow);
    check_no_files_ = new QCheckBox(tr("Skip file listing"), browse_expert_);
    check_no_blocks_ = new QCheckBox(tr("Skip block inventory"), browse_expert_);
    bl->addWidget(check_no_files_);
    bl->addWidget(check_no_blocks_);
    ev->addWidget(browse_expert_);

    expert_body_->setMaximumHeight(0);
    expert_body_->setVisible(false);
    main->addWidget(expert_body_);
    connect(expert_toggle_, &QToolButton::toggled, this, &ScanConfigDialog::setExpertOpen);

    main->addStretch();

    // Buttons
    auto *buttons = new QHBoxLayout();
    buttons->addStretch();
    auto *cancel = new QPushButton(tr("Cancel"), this);
    start_button_ = new QPushButton(tr("Scan"), this);
    start_button_->setObjectName("primaryBtn");
    start_button_->setDefault(true);
    buttons->addWidget(cancel);
    buttons->addWidget(start_button_);
    main->addLayout(buttons);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(start_button_, &QPushButton::clicked, this, &QDialog::accept);

    connect(mode_browse_, &QPushButton::toggled, this, &ScanConfigDialog::onModeChanged);
    connect(root_list_, &QListWidget::currentRowChanged, this, &ScanConfigDialog::onRootChanged);
}

void ScanConfigDialog::fillRoots() {
    root_list_->clear();
    bool anySnapshot = false;
    for (const auto &r : roots_) {
        anySnapshot = anySnapshot || r.is_snapshot;
        const QString detail = QStringLiteral("%1 · ID %2 · gen %3")
                                   .arg(r.name.empty() ? QStringLiteral("-") : QString::fromStdString(r.name))
                                   .arg(r.root_id)
                                   .arg(r.latest_generation);
        auto *item = new QListWidgetItem(QString::fromStdString(r.label) + QStringLiteral("\n") + detail);
        item->setData(Qt::UserRole, static_cast<qulonglong>(r.root_id));
        root_list_->addItem(item);
    }
    check_snapshots_->setEnabled(anySnapshot);
    if (!anySnapshot) check_snapshots_->setToolTip(tr("This image has no snapshots"));
    if (root_list_->count() > 0) root_list_->setCurrentRow(0);
}

void ScanConfigDialog::onRootChanged() {
    const int row = root_list_->currentRow();
    generation_combo_->clear();
    if (row < 0 || row >= static_cast<int>(roots_.size())) return;
    const auto &root = roots_[static_cast<std::size_t>(row)];
    generation_combo_->addItem(tr("Latest (%1)").arg(root.latest_generation), kLatest);
    for (uint64_t gen : root.available_generations) {
        if (gen != root.latest_generation) generation_combo_->addItem(tr("%1").arg(gen), static_cast<qulonglong>(gen));
    }
}

void ScanConfigDialog::onModeChanged() {
    const bool recover = mode_recover_->isChecked();
    recover_box_->setVisible(recover);
    generation_row_->setVisible(recover);
    browse_expert_->setVisible(!recover);
    start_button_->setText(recover ? tr("Recover") : tr("Scan"));
    adjustSize();
}

void ScanConfigDialog::setExpertOpen(bool open) {
    expert_toggle_->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    auto *anim = new QPropertyAnimation(expert_body_, "maximumHeight", this);
    anim->setDuration(160);
    if (open) {
        expert_body_->setVisible(true);
        anim->setStartValue(0);
        anim->setEndValue(expert_body_->sizeHint().height());
        connect(anim, &QPropertyAnimation::finished, this, [this]() { expert_body_->setMaximumHeight(QWIDGETSIZE_MAX); });
    } else {
        anim->setStartValue(expert_body_->height());
        anim->setEndValue(0);
        connect(anim, &QPropertyAnimation::finished, this, [this]() { expert_body_->setVisible(false); });
    }
    anim->start(QAbstractAnimation::DeleteWhenStopped);
}

void ScanConfigDialog::preselectDeepRecovery() { mode_recover_->setChecked(true); }

ScanConfigResult ScanConfigDialog::getConfiguration() const {
    ScanConfigResult r;
    if (auto *item = root_list_->currentItem()) r.target_root_id = item->data(Qt::UserRole).toULongLong();
    r.is_deep_recovery = mode_recover_->isChecked();

    if (r.is_deep_recovery) {
        const qulonglong gen = generation_combo_->currentData().toULongLong();
        if (gen != kLatest) r.target_generation = gen;
        r.all_generations = check_backups_->isChecked();
        r.sweep_stale_leaves = check_sweep_->isChecked();
        r.include_snapshots = check_snapshots_->isChecked() && check_snapshots_->isEnabled();
        r.recover_kind = kind_combo_->currentData().toString().toStdString();
        r.min_confidence = tier_combo_->currentText().toStdString();
        r.include_paths = patternsOf(include_edit_);
        r.exclude_paths = patternsOf(exclude_edit_);
        r.extract_files = check_extract_->isChecked();
        r.output_directory = output_edit_->text().trimmed().toStdString();
    } else {
        r.hash_mode = hash_none_->isChecked() ? "none" : hash_full_->isChecked() ? "full" : "quick";
        r.no_files = check_no_files_->isChecked();
        r.no_blocks = check_no_blocks_->isChecked();
    }
    return r;
}
