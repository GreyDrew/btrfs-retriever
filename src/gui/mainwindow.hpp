/**
 * @file mainwindow.hpp
 * @brief Main application window for Btrfs Retriever GUI.
 */
#ifndef MAINWINDOW_HPP
#define MAINWINDOW_HPP

#include <QMainWindow>
#include <QDialog>
#include <QAction>
#include <QActionGroup>
#include <QMenu>
#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QToolButton>
#include <QPushButton>
#include <QString>
#include <QByteArray>
#include <QPoint>
#include <QMap>
#include <cstdint>
#include <memory>
#include <optional>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QTreeWidget;
class QTreeWidgetItem;
class QSplitter;
class QTreeView;
class BusyOverlay;
class WelcomePage;
class FileBrowser;
class LogViewer;
class ManifestModel;
class JobController;

// Defined in widgets/scan_config_dialog.hpp; only used by reference/pointer here.
struct ScanConfigResult;

namespace bfr::gui {
  class GuiApi;
  struct JobProgress;
  struct JobResult;
  struct RecoverySummary;
  enum class JobState;
}

// --- Settings structs mirroring the CLI flags -------------------------------

struct ScanSettings {
    enum class HashMode { Quick, None, Full };
    HashMode hashMode = HashMode::Quick;
    bool noFiles = false;
    bool noBlocks = false;
    bool allowSameDevice = false;
    bool quiet = false;

    /// Subvolume to read. 5 is the top-level tree; @home is usually 257+.
    uint64_t targetRootId = 5;
    /// Only meaningful for recovery: a plain scan always reads the newest tree.
    std::optional<uint64_t> targetGeneration;
};

/// Mirrors `bfr-cli recover`. `noExtract` is --no-extract: rate and record,
/// write nothing. There is no --dry-run on recover; that is extract-only.
struct RecoverSettings {
    uint64_t targetRootId = 5;
    bool allGenerations = false;
    std::optional<uint64_t> generation;
    bool findDeleted = true;
    uint64_t maxScanBytes = 0;          ///< 0 = unbounded
    QString minConfidence = QStringLiteral("T3");
    bool noExtract = false;
    bool allowOverwrite = false;
    QString outputDirectory;            ///< empty = <run>/recovered
};

struct ExtractSettings {
    bool dryRun = false;
    bool allowOverwrite = false;
};

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    void openImage(const QString &path);
    void loadRun(const QString &path);

protected:
    void closeEvent(QCloseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private slots:
    // Core actions
    void onOpenImage();
    void onOpenRun();
    void onCloseRun();
    void onDeleteRun();
    /// Creates a fresh, uniquely named run folder inside a workspace folder the user picks.
    /// Returns an empty string if the user cancels or the folder cannot be created.
    QString createRunDirectory();
    void onNewScan();
    void onRecoverSelected();
    void onExtractSelected();
    void onVerifySelected();
    void onCancelJob();
    void onAbout();
    void onAuditImage();
    void onShowResults();
    void onSealRun();
    void onVerifySeal();
    void onCompareRuns();

    // UI updates
    void onManifestSelectionChanged();
    void onScopeSelectionChanged(QTreeWidgetItem *current, QTreeWidgetItem *previous);
    void onFilterTextChanged(const QString &text);

    // Manifest context menu
    void onManifestContextMenu(const QPoint &pos);
    void onCopySelectedPaths();
    void onTagSelected();
    void onClearTag();

    // Job controller signals
    void onJobStateChanged(bfr::gui::JobState state, const QString &message);
    void onJobProgress(const bfr::gui::JobProgress &progress);
    void onJobCompleted(const bfr::gui::JobResult &result);

private:
    void setupUi();
    void setupMenuBar();
    void setupStatusBar();
    void setupManifestView();      ///< column sizing, sorting, context-menu policy
    void connectSignals();
    void setWorkspaceActive(bool active);
    void setJobRunning(bool running);
    void refreshStats();
    void refreshScopeTree();
    void updateInspector();
    void updateContext(const QString &runDir = QString());
    QString currentScopePrefix() const;

    // Scan / recover configuration
    void showRecoverySummary(const bfr::gui::RecoverySummary &summary);
    bool chooseScanConfiguration(ScanConfigResult *out, bool preferDeep);
    void startStandardScan(const QString &runDir, const ScanConfigResult &cfg);
    void startDeepRecovery(const QString &runDir, const ScanConfigResult &cfg);

    // Theme
    void applyTheme(const QString &name);   ///< a theme id; see theme.cpp

    // Recent runs
    void addRecentRun(const QString &path);
    void updateRecentRunsMenu();

    // Per-run analyst tags (stored beside the run, never in the manifest)
    void loadTags();
    void saveTags();
    QString tagFor(const QString &path) const;

    void updateWelcome();   ///< welcome page when nothing is open, workspace otherwise
    void renderHex();       ///< redraws the hex or text preview from hex_bytes_

    // Utilities
    static QString formatBytes(uint64_t bytes);
    static QString hexPreview(const QByteArray &data);
    QStringList selectedManifestPaths() const;

    // --- Core state ---
    std::unique_ptr<bfr::gui::GuiApi> api_;
    std::unique_ptr<JobController> job_controller_;
    ScanSettings scan_settings_;
    RecoverSettings recover_settings_;
    ExtractSettings extract_settings_;

    QString current_run_dir_;
    QString current_image_path_;
    QMap<QString, QString> tags_;             ///< path -> analyst note

    // --- Core UI widgets ---
    FileBrowser *file_browser_ = nullptr;
    LogViewer *log_viewer_ = nullptr;
    ManifestModel *manifest_model_ = nullptr;
    QTreeWidget *scope_tree_ = nullptr;
    QLineEdit *search_box_ = nullptr;
    QPlainTextEdit *hex_view_ = nullptr;
    QToolButton *hex_ascii_btn_ = nullptr;
    QByteArray hex_bytes_;                    ///< first 64 KB of the selected file
    quint64 hex_total_ = 0;                   ///< its full size
    BusyOverlay *overlay_ = nullptr;
    WelcomePage *welcome_ = nullptr;
    QAction *action_audit_ = nullptr;
    QAction *action_results_ = nullptr;
    QAction *action_seal_ = nullptr;
    QAction *action_verify_seal_ = nullptr;
    QAction *action_compare_ = nullptr;
    QSplitter *main_splitter_ = nullptr;
    QSplitter *vertical_splitter_ = nullptr;

    // --- Context header labels ---
    QLabel *run_value_ = nullptr;
    QLabel *engine_value_ = nullptr;
    QLabel *source_value_ = nullptr;
    QLabel *fs_value_ = nullptr;
    QLabel *scope_value_ = nullptr;           ///< "Root 257 (@home) · Gen 1452"
    QLabel *engine_status_dot_ = nullptr;

    // --- Stats ---
    QLabel *stat_selected_ = nullptr;
    QLabel *stat_recoverable_count_ = nullptr;
    QLabel *stat_partial_count_ = nullptr;
    QLabel *stat_unresolved_count_ = nullptr;

    // --- Breadcrumb ---
    QPushButton *breadcrumb_path_ = nullptr;

    // --- Inspector ---
    QLabel *meta_path_ = nullptr;
    QLabel *meta_status_ = nullptr;
    QLabel *meta_inode_ = nullptr;
    QLabel *meta_size_ = nullptr;
    QLabel *meta_checksum_ = nullptr;
    QLabel *meta_evidence_ = nullptr;
    QLabel *meta_generation_ = nullptr;       ///< recovery view
    QLabel *meta_tag_ = nullptr;              ///< analyst notes
    QToolButton *copy_inode_btn_ = nullptr;
    QToolButton *copy_checksum_btn_ = nullptr;

    // --- Toolbar buttons ---
    QToolButton *btn_open_image_ = nullptr;
    QToolButton *btn_open_run_ = nullptr;
    QToolButton *btn_scan_ = nullptr;
    QToolButton *btn_recover_ = nullptr;      ///< NEW
    QToolButton *btn_extract_ = nullptr;
    QToolButton *btn_verify_ = nullptr;
    QToolButton *clear_log_btn_ = nullptr;

    // --- Actions (menus & shortcuts) ---
    QAction *action_open_image_ = nullptr;
    QAction *action_open_run_ = nullptr;
    QAction *action_close_run_ = nullptr;
    QAction *action_delete_run_ = nullptr;
    QAction *action_exit_ = nullptr;
    QAction *action_scan_ = nullptr;
    QAction *action_recover_ = nullptr;       ///< NEW
    QAction *action_extract_ = nullptr;
    QAction *action_verify_ = nullptr;
    QAction *action_cancel_ = nullptr;
    QAction *action_refresh_ = nullptr;
    QAction *action_about_ = nullptr;

    // --- Flag actions (for menu state) ---
    QAction *action_hash_quick_ = nullptr;
    QAction *action_hash_none_ = nullptr;
    QAction *action_hash_full_ = nullptr;
    QAction *action_no_files_ = nullptr;
    QAction *action_no_blocks_ = nullptr;
    QAction *action_allow_same_device_ = nullptr;
    QAction *action_quiet_ = nullptr;
    QAction *action_dry_run_ = nullptr;
    QAction *action_allow_overwrite_ = nullptr;

    // --- Menus ---
    QMenu *recentRunsMenu_ = nullptr;
};

#endif // MAINWINDOW_HPP
