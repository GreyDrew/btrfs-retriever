#ifndef SCAN_CONFIG_DIALOG_HPP
#define SCAN_CONFIG_DIALOG_HPP

#include <QDialog>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "bfr/gui_api.hpp"

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QListWidget;
class QPushButton;
class QRadioButton;
class QToolButton;
class QWidget;

/// What the user chose; consumed by MainWindow to build a scan or recover request.
struct ScanConfigResult {
    uint64_t target_root_id = 5;
    std::optional<uint64_t> target_generation;  // nullopt = latest

    bool is_deep_recovery = false;  // false: scan and browse; true: scan, then recover
    bool all_generations = false;   // also read the superblock's backup roots

    std::string recover_kind = "deleted";    // "deleted", "previous" or "all"
    std::vector<std::string> include_paths;  // --path
    std::vector<std::string> exclude_paths;  // --exclude
    std::string min_confidence = "T3";       // "T1".."T5"
    bool extract_files = true;               // false = rate only
    bool sweep_stale_leaves = true;          // --find-deleted
    bool include_snapshots = false;          // --snapshots
    std::string output_directory;            // empty = <run folder>/recovered

    std::string hash_mode = "quick";  // "quick", "none", "full" (browse mode)
    bool no_files = false;
    bool no_blocks = false;
};

/// Two modes (Browse / Recover), the subvolume list, and only the options that apply.
class ScanConfigDialog : public QDialog {
    Q_OBJECT

public:
    explicit ScanConfigDialog(const std::vector<bfr::gui::BtrfsRootInfo> &roots, QWidget *parent = nullptr);

    ScanConfigResult getConfiguration() const;
    void preselectDeepRecovery();

private:
    void buildUi();
    void fillRoots();
    void onRootChanged();
    void onModeChanged();
    void setExpertOpen(bool open);

    std::vector<bfr::gui::BtrfsRootInfo> roots_;

    QPushButton *mode_browse_ = nullptr;
    QPushButton *mode_recover_ = nullptr;
    QListWidget *root_list_ = nullptr;

    QWidget *recover_box_ = nullptr;
    QComboBox *kind_combo_ = nullptr;
    QComboBox *tier_combo_ = nullptr;
    QCheckBox *check_backups_ = nullptr;
    QCheckBox *check_sweep_ = nullptr;
    QCheckBox *check_snapshots_ = nullptr;
    QCheckBox *check_extract_ = nullptr;
    QLineEdit *include_edit_ = nullptr;
    QLineEdit *exclude_edit_ = nullptr;
    QLineEdit *output_edit_ = nullptr;
    QPushButton *output_browse_ = nullptr;

    QToolButton *expert_toggle_ = nullptr;
    QWidget *expert_body_ = nullptr;
    QWidget *generation_row_ = nullptr;
    QComboBox *generation_combo_ = nullptr;
    QWidget *browse_expert_ = nullptr;
    QRadioButton *hash_quick_ = nullptr;
    QRadioButton *hash_none_ = nullptr;
    QRadioButton *hash_full_ = nullptr;
    QCheckBox *check_no_files_ = nullptr;
    QCheckBox *check_no_blocks_ = nullptr;

    QPushButton *start_button_ = nullptr;
};

#endif  // SCAN_CONFIG_DIALOG_HPP
