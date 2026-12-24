/**
 * @file mainwindow.cpp
 * @brief Main Application Window (workspace UI).
 */
#include "mainwindow.hpp"
#include "branding.hpp"
#include "theme.hpp"
#include <QTimer>
#include "widgets/about_dialog.hpp"
#include "widgets/busy_overlay.hpp"
#include "widgets/welcome_page.hpp"
#include "widgets/file_browser.hpp"
#include "widgets/log_viewer.hpp"
#include "widgets/recovery_results_dialog.hpp"
#include "widgets/scan_config_dialog.hpp"
#include "models/manifest_model.hpp"
#include "job_controller.hpp"

#include <algorithm>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QClipboard>
#include <QColor>
#include <QDesktopServices>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QIcon>
#include <QPixmap>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QSortFilterProxyModel>
#include <QTableWidget>
#include <QTextStream>
#include <QSplitter>
#include <QStatusBar>
#include <QStyle>
#include <QTextEdit>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QVBoxLayout>

#include <functional>

#include "bfr/gui_api.hpp"

namespace {
    constexpr qint64 kHexPreviewBytes = 64 * 1024;  // first 64 KB of a file

    // Layout constants
    constexpr int LEFT_PANEL_WIDTH = 240;
    constexpr int CENTER_PANEL_WIDTH = 660;
    constexpr int RIGHT_PANEL_WIDTH = 500;
    constexpr int LOG_PANEL_HEIGHT = 160;
    constexpr int MAIN_PANEL_HEIGHT = 650;
    
    // Status bar message duration
    constexpr int STATUS_MESSAGE_DURATION = 5000;
    
    // Recent runs settings
    constexpr int MAX_RECENT_RUNS = 5;
    const QString RECENT_RUNS_KEY = "recentRuns";

    QLabel* makePaneHeader(const QString& text) {
        auto *l = new QLabel(text.toUpper());
        l->setObjectName("paneHeader");
        return l;
    }

    QFrame* makeBadge(const QString& label, const QString& tone, QLabel** countOut = nullptr) {
        auto *frame = new QFrame();
        frame->setObjectName("badge");
        auto *layout = new QHBoxLayout(frame);
        layout->setContentsMargins(10, 4, 10, 4);
        layout->setSpacing(6);

        auto *dot = new QLabel("●");
        dot->setObjectName("dot");
        dot->setProperty("tone", tone);

        auto *count = new QLabel("0");
        auto *txt = new QLabel(label);

        layout->addWidget(dot);
        layout->addWidget(count);
        layout->addWidget(txt);

        if (countOut) *countOut = count;
        return frame;
    }

    QToolButton* makeCopyButton() {
        auto *btn = new QToolButton();
        btn->setObjectName("copyBtn");
        btn->setText("⧉");
        btn->setToolTip(QObject::tr("Copy"));
        btn->setCursor(Qt::PointingHandCursor);
        return btn;
    }

    QIcon getStandardIcon(QStyle::StandardPixmap pixmap) {
        return QApplication::style()->standardIcon(pixmap);
    }
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , api_(std::make_unique<bfr::gui::GuiApi>())
    , job_controller_(std::make_unique<JobController>(this))
{
    job_controller_->setApi(std::move(api_));
    
    setupUi();
    setupMenuBar();
    setupStatusBar();
    setupManifestView();
    connectSignals();
    setWorkspaceActive(false);
    updateInspector();
    refreshScopeTree();
    updateContext();
    setWindowTitle(tr("Btrfs Retriever"));
    setAcceptDrops(true);
    QSize initialSize(1400, 860);
    if (const QScreen *s = screen()) initialSize = initialSize.boundedTo(s->availableGeometry().size());
    resize(initialSize);
    {
        QSettings settings;
        restoreGeometry(settings.value("window/geometry").toByteArray());
        if (main_splitter_) main_splitter_->restoreState(settings.value("window/mainSplitter").toByteArray());
        if (vertical_splitter_) vertical_splitter_->restoreState(settings.value("window/verticalSplitter").toByteArray());
    }
    updateRecentRunsMenu();
    updateWelcome();
}

MainWindow::~MainWindow() {
    saveTags();
}

void MainWindow::setupUi() {
    auto *root = new QWidget(this);
    root->setObjectName("centralRoot");
    
    auto *rootLayout = new QVBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // --- 1. Top Toolbar ---
    auto *toolbar = new QFrame(root);
    toolbar->setObjectName("toolbar");
    auto *tb = new QHBoxLayout(toolbar);
    tb->setContentsMargins(16, 8, 16, 8);
    tb->setSpacing(8);

    btn_open_image_ = new QToolButton();
    btn_open_image_->setText(tr("Open Image"));
    btn_open_image_->setIcon(getStandardIcon(QStyle::SP_DialogOpenButton));
    btn_open_image_->setIconSize(QSize(16, 16));
    btn_open_image_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    tb->addWidget(btn_open_image_);

    btn_scan_ = new QToolButton();
    btn_scan_->setText(tr("Scan"));
    btn_scan_->setIcon(getStandardIcon(QStyle::SP_MediaPlay));
    btn_scan_->setIconSize(QSize(16, 16));
    btn_scan_->setObjectName("primaryBtn");
    btn_scan_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    tb->addWidget(btn_scan_);

    btn_recover_ = new QToolButton();
    btn_recover_->setText(tr("Recover"));
    btn_recover_->setIcon(getStandardIcon(QStyle::SP_BrowserReload));
    btn_recover_->setIconSize(QSize(16, 16));
    btn_recover_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    tb->addWidget(btn_recover_);

    btn_extract_ = new QToolButton();
    btn_extract_->setText(tr("Extract"));
    btn_extract_->setIcon(getStandardIcon(QStyle::SP_DialogSaveButton));
    btn_extract_->setIconSize(QSize(16, 16));
    btn_extract_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    tb->addWidget(btn_extract_);

    btn_verify_ = new QToolButton();
    btn_verify_->setText(tr("Verify"));
    btn_verify_->setIcon(getStandardIcon(QStyle::SP_DialogApplyButton));
    btn_verify_->setIconSize(QSize(16, 16));
    btn_verify_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    tb->addWidget(btn_verify_);

    for (auto *button : {btn_open_image_, btn_scan_, btn_recover_, btn_extract_, btn_verify_}) {
        button->setMinimumHeight(32);
        button->setCursor(Qt::PointingHandCursor);
    }

    tb->addStretch();

    rootLayout->addWidget(toolbar);

    // --- 2. Workspace Context Header ---
    auto *header = new QFrame(root);
    header->setObjectName("workspaceHeader");
    auto *hl = new QHBoxLayout(header);
    hl->setContentsMargins(16, 8, 16, 8);
    hl->setSpacing(24);

    auto mkCtx = [&](const QString &k, QLabel **out, bool isStatus = false) {
        auto *group = new QFrame();
        auto *gl = new QHBoxLayout(group);
        gl->setContentsMargins(0, 0, 0, 0);
        gl->setSpacing(8);
        
        auto *kl = new QLabel(k.toUpper());
        kl->setObjectName("wsLabel");
        
        auto *vl = new QLabel("-");
        vl->setObjectName(isStatus ? "wsValueGood" : "wsValue");
        if (isStatus) {
            engine_status_dot_ = new QLabel("●");
            engine_status_dot_->setObjectName("dot");
            gl->addWidget(engine_status_dot_);
        }
        
        *out = vl;
        gl->addWidget(kl);
        gl->addWidget(vl);
        hl->addWidget(group);
    };

    mkCtx(tr("Run"), &run_value_);
    mkCtx(tr("Engine"), &engine_value_, true);
    mkCtx(tr("Scope"), &scope_value_);
    hl->addStretch();
    mkCtx(tr("Source"), &source_value_);
    mkCtx(tr("FS"), &fs_value_);
    
    rootLayout->addWidget(header);

    // --- 3. Main Splitter ---
    main_splitter_ = new QSplitter(Qt::Horizontal, root);
    main_splitter_->setHandleWidth(1);
    main_splitter_->setChildrenCollapsible(false);

    // -- Left: Scope --
    auto *left = new QFrame(main_splitter_);
    left->setObjectName("pane");
    auto *ll = new QVBoxLayout(left);
    ll->setContentsMargins(0, 0, 0, 0);
    ll->setSpacing(0);
    
    ll->addWidget(makePaneHeader(tr("Scope & Roots")));
    
    scope_tree_ = new QTreeWidget(left);
    scope_tree_->setObjectName("scopeTree");
    scope_tree_->setHeaderHidden(true);
    scope_tree_->setRootIsDecorated(true);
    scope_tree_->setIndentation(14);
    ll->addWidget(scope_tree_, 1);
    main_splitter_->addWidget(left);

    // -- Center: Manifest --
    auto *center = new QFrame(main_splitter_);
    center->setObjectName("paneCenter");
    auto *cl = new QVBoxLayout(center);
    cl->setContentsMargins(0, 0, 0, 0);
    cl->setSpacing(0);

    auto *centerTop = new QFrame(center);
    auto *ctLayout = new QVBoxLayout(centerTop);
    ctLayout->setContentsMargins(16, 12, 16, 12);
    ctLayout->setSpacing(12);

    auto *statsRow = new QFrame();
    statsRow->setObjectName("statsBar");
    auto *srLayout = new QHBoxLayout(statsRow);
    srLayout->setContentsMargins(0, 0, 0, 0);
    srLayout->setSpacing(12);
    srLayout->addWidget(makeBadge(tr("Recoverable"), "success", &stat_recoverable_count_));
    srLayout->addWidget(makeBadge(tr("Partial"), "warning", &stat_partial_count_));
    srLayout->addWidget(makeBadge(tr("Unresolved"), "error", &stat_unresolved_count_));
    srLayout->addStretch();
    stat_selected_ = new QLabel(tr("Selected: 0 items"));
    stat_selected_->setObjectName("statText");
    srLayout->addWidget(stat_selected_);
    ctLayout->addWidget(statsRow);

    auto *bcFrame = new QFrame();
    auto *bcLayout = new QHBoxLayout(bcFrame);
    bcLayout->setContentsMargins(0, 0, 0, 0);
    bcLayout->setSpacing(4);
    breadcrumb_path_ = new QPushButton(tr("All recovered items"));
    breadcrumb_path_->setObjectName("breadcrumb");
    breadcrumb_path_->setCursor(Qt::PointingHandCursor);
    bcLayout->addWidget(breadcrumb_path_);
    bcLayout->addStretch();
    ctLayout->addWidget(bcFrame);
    cl->addWidget(centerTop);

    auto *searchRow = new QFrame(center);
    searchRow->setObjectName("searchRow");
    auto *srl = new QHBoxLayout(searchRow);
    srl->setContentsMargins(16, 8, 16, 8);
    search_box_ = new QLineEdit(searchRow);
    search_box_->setObjectName("searchBox");
    search_box_->setPlaceholderText(tr("Filter files by path or name..."));
    search_box_->setClearButtonEnabled(true);
    srl->addWidget(search_box_);
    cl->addWidget(searchRow);

    manifest_model_ = new ManifestModel(this);
    file_browser_ = new FileBrowser(manifest_model_, this);
    file_browser_->setChromeVisible(false);
    cl->addWidget(file_browser_, 1);
    main_splitter_->addWidget(center);

    // -- Right: Inspector --
    auto *right = new QFrame(main_splitter_);
    right->setObjectName("pane");
    auto *rl = new QVBoxLayout(right);
    rl->setContentsMargins(0, 0, 0, 0);
    rl->setSpacing(0);
    
    rl->addWidget(makePaneHeader(tr("Inspector: Selected Item")));
    
    auto *meta = new QFrame(right);
    meta->setObjectName("inspectorMeta");
    auto *ml = new QVBoxLayout(meta);
    ml->setContentsMargins(16, 16, 16, 16);
    ml->setSpacing(12);
    
    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(10);
    grid->setColumnStretch(1, 1);

    auto addMetaRow = [&](const QString &key, QLabel **valOut, bool addCopy = false) {
        auto *k = new QLabel(key);
        k->setObjectName("metaKey");
        
        auto *vFrame = new QFrame();
        auto *vl = new QHBoxLayout(vFrame);
        vl->setContentsMargins(0, 0, 0, 0);
        vl->setSpacing(6);
        
        auto *v = new QLabel("-");
        v->setObjectName("metaVal");
        v->setWordWrap(true);
        v->setTextInteractionFlags(Qt::TextSelectableByMouse);
        
        // Long paths and checksums must not widen the panel or push out the copy button.
        v->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        vl->addWidget(v, 1);
        if (addCopy) {
            auto *copyBtn = makeCopyButton();
            vl->addWidget(copyBtn);
            if (key == tr("Inode:")) copy_inode_btn_ = copyBtn;
            if (key == tr("Checksum:")) copy_checksum_btn_ = copyBtn;
        }
        
        const int row = grid->rowCount();
        grid->addWidget(k, row, 0, Qt::AlignTop);
        grid->addWidget(vFrame, row, 1, Qt::AlignTop);
        *valOut = v;
    };

    addMetaRow(tr("Path:"), &meta_path_);
    addMetaRow(tr("Status:"), &meta_status_);
    addMetaRow(tr("Inode:"), &meta_inode_, true);
    addMetaRow(tr("Size:"), &meta_size_);
    addMetaRow(tr("Generation:"), &meta_generation_);
    addMetaRow(tr("Checksum:"), &meta_checksum_, true);
    addMetaRow(tr("Evidence:"), &meta_evidence_);
    addMetaRow(tr("Tag:"), &meta_tag_);
    
    ml->addLayout(grid);
    rl->addWidget(meta);

    auto *hexHeader = new QFrame(right);
    hexHeader->setObjectName("hexHeader");
    auto *hhl = new QHBoxLayout(hexHeader);
    hhl->setContentsMargins(16, 6, 16, 6);
    hhl->setSpacing(8);

    auto *hexColumns = new QLabel("OFFSET    00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F  ASCII");
    hexColumns->setObjectName("hexLabel");
    // The column ruler may be clipped, so the Text button always stays visible.
    hexColumns->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    hhl->addWidget(hexColumns, 1);
    hex_ascii_btn_ = new QToolButton();
    hex_ascii_btn_->setObjectName("flatBtn");
    hex_ascii_btn_->setText(tr("Text"));
    hex_ascii_btn_->setToolTip(tr("Show as text"));
    hex_ascii_btn_->setCheckable(true);
    hhl->addWidget(hex_ascii_btn_);
    rl->addWidget(hexHeader);

    hex_view_ = new QPlainTextEdit(right);
    hex_view_->setObjectName("hexView");
    hex_view_->setReadOnly(true);
    hex_view_->setLineWrapMode(QPlainTextEdit::NoWrap);
    rl->addWidget(hex_view_, 1);
    
    main_splitter_->addWidget(right);

    main_splitter_->setStretchFactor(0, 0);
    main_splitter_->setStretchFactor(1, 1);
    main_splitter_->setStretchFactor(2, 0);
    main_splitter_->setSizes({LEFT_PANEL_WIDTH, CENTER_PANEL_WIDTH, RIGHT_PANEL_WIDTH});

    vertical_splitter_ = new QSplitter(Qt::Vertical, root);
    vertical_splitter_->setHandleWidth(1);
    vertical_splitter_->setChildrenCollapsible(false);
    vertical_splitter_->addWidget(main_splitter_);

    auto *logPane = new QFrame(vertical_splitter_);
    logPane->setObjectName("pane");
    auto *logl = new QVBoxLayout(logPane);
    logl->setContentsMargins(0, 0, 0, 0);
    logl->setSpacing(0);
    
    auto *logHeader = new QFrame();
    logHeader->setObjectName("logHeader");
    auto *lhLayout = new QHBoxLayout(logHeader);
    lhLayout->setContentsMargins(16, 0, 16, 0);
    
    auto *logTitle = new QLabel(tr("ACTIVITY / LOG"));
    logTitle->setObjectName("logTitle");
    lhLayout->addWidget(logTitle);
    lhLayout->addStretch();
    
    clear_log_btn_ = new QToolButton();
    clear_log_btn_->setText(tr("Clear"));
    clear_log_btn_->setObjectName("flatBtn");
    lhLayout->addWidget(clear_log_btn_);
    
    logl->addWidget(logHeader);
    
    log_viewer_ = new LogViewer(logPane);
    if (auto *te = log_viewer_->findChild<QTextEdit*>()) {
        te->setObjectName("logView");
    }
    logl->addWidget(log_viewer_, 1);
    vertical_splitter_->addWidget(logPane);
    
    vertical_splitter_->setStretchFactor(0, 4);
    vertical_splitter_->setStretchFactor(1, 1);
    vertical_splitter_->setSizes({MAIN_PANEL_HEIGHT, LOG_PANEL_HEIGHT});

    rootLayout->addWidget(vertical_splitter_, 1);

    welcome_ = new WelcomePage(root);
    rootLayout->addWidget(welcome_, 1);
    connect(welcome_, &WelcomePage::openImageRequested, this, &MainWindow::onOpenImage);
    connect(welcome_, &WelcomePage::openRunRequested, this, &MainWindow::onOpenRun);
    connect(welcome_, &WelcomePage::recentRunRequested, this, &MainWindow::loadRun);

    setCentralWidget(root);

    overlay_ = new BusyOverlay(root);
    connect(overlay_, &BusyOverlay::cancelRequested, this, &MainWindow::onCancelJob);
}

void MainWindow::setupManifestView() {
    if (auto *tv = file_browser_->findChild<QTreeView*>()) {
        tv->setObjectName("manifestTree");
        tv->setSortingEnabled(true);
        tv->setContextMenuPolicy(Qt::CustomContextMenu);
        tv->header()->setStretchLastSection(false);
        tv->header()->setSectionResizeMode(QHeaderView::Interactive);
        tv->header()->setSectionsMovable(true);
        tv->header()->setSectionsClickable(true);
        tv->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        tv->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        tv->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    }
}

void MainWindow::setupMenuBar() {
    // --- File Menu ---
    QMenu *fileMenu = menuBar()->addMenu(tr("&File"));
    
    action_open_image_ = fileMenu->addAction(getStandardIcon(QStyle::SP_DialogOpenButton), tr("&Open Image..."), this, &MainWindow::onOpenImage);
    action_open_image_->setShortcut(QKeySequence("Ctrl+O"));
    
    action_open_run_ = fileMenu->addAction(tr("&Open Existing Run..."), this, &MainWindow::onOpenRun);
    action_open_run_->setShortcut(QKeySequence("Ctrl+Shift+O"));
    
    recentRunsMenu_ = fileMenu->addMenu(tr("Recent &Runs"));
    updateRecentRunsMenu();

    action_close_run_ = fileMenu->addAction(tr("&Close Run"), this, &MainWindow::onCloseRun);
    action_close_run_->setEnabled(false);
    action_delete_run_ = fileMenu->addAction(tr("&Delete Run Folder..."), this, &MainWindow::onDeleteRun);
    action_delete_run_->setEnabled(false);
    
    fileMenu->addSeparator();
    
    QAction *exportAction = fileMenu->addAction(tr("&Export Manifest..."), this, [this]() {
        if (current_run_dir_.isEmpty()) {
            QMessageBox::warning(this, tr("No Run"), tr("Open or scan a run first."));
            return;
        }
        const QString fileName = QFileDialog::getSaveFileName(this, tr("Export Manifest"),
            current_run_dir_ + "/manifest_export.csv", tr("CSV Files (*.csv)"));
        if (fileName.isEmpty()) return;
        auto *api = job_controller_->api();
        bfr::gui::ManifestFilter filter;
        filter.limit = 0;  // all entries
        auto queried = api->query_manifest(current_run_dir_.toStdString(), filter);
        if (!bfr::gui::is_success(queried)) {
            QMessageBox::warning(this, tr("Export failed"), QString::fromStdString(std::get<bfr::gui::GuiError>(queried).message));
            return;
        }
        QFile out(fileName);
        if (!out.open(QFile::WriteOnly | QFile::Truncate | QFile::Text)) {
            QMessageBox::warning(this, tr("Export failed"), out.errorString());
            return;
        }
        const auto csvField = [](const QString &text) {
            QString quoted = text;
            quoted.replace(QLatin1Char('"'), QStringLiteral("\"\""));
            return "\"" + quoted + "\"";
        };
        QTextStream stream(&out);
        stream << "path,type,size,status,inode,generation\n";
        for (const auto &entry : bfr::gui::get_value(queried).entries) {
            stream << csvField(QString::fromStdString(entry.path)) << ','
                   << (entry.is_directory ? "dir" : "file") << ',' << entry.size << ','
                   << csvField(QString::fromLatin1(bfr::gui::to_string(entry.status))) << ','
                   << (entry.inode ? QString::number(*entry.inode) : QString()) << ','
                   << (entry.generation ? QString::number(*entry.generation) : QString()) << '\n';
        }
        statusBar()->showMessage(tr("Manifest exported to %1").arg(fileName), STATUS_MESSAGE_DURATION);
    });
    exportAction->setShortcut(QKeySequence("Ctrl+Shift+E"));
    
    fileMenu->addSeparator();
    
    action_exit_ = fileMenu->addAction(tr("E&xit"), this, &QMainWindow::close);
    action_exit_->setShortcut(QKeySequence("Ctrl+Q"));

    // --- Run Menu ---
    QMenu *runMenu = menuBar()->addMenu(tr("&Run"));
    
    action_scan_ = runMenu->addAction(getStandardIcon(QStyle::SP_MediaPlay), tr("&Scan..."), this, &MainWindow::onNewScan);
    action_scan_->setShortcut(QKeySequence("F5"));
    
    action_recover_ = runMenu->addAction(getStandardIcon(QStyle::SP_BrowserReload), tr("&Recover Deleted..."), this, &MainWindow::onRecoverSelected);
    action_recover_->setShortcut(QKeySequence("F6"));
    
    action_extract_ = runMenu->addAction(getStandardIcon(QStyle::SP_DialogSaveButton), tr("&Extract Selected..."), this, &MainWindow::onExtractSelected);
    action_extract_->setShortcut(QKeySequence("Ctrl+E"));
    
    action_verify_ = runMenu->addAction(getStandardIcon(QStyle::SP_DialogApplyButton), tr("&Verify..."), this, &MainWindow::onVerifySelected);
    action_verify_->setShortcut(QKeySequence("Ctrl+Shift+V"));
    
    runMenu->addSeparator();
    
    action_cancel_ = runMenu->addAction(tr("&Cancel"), this, &MainWindow::onCancelJob);
    action_cancel_->setShortcut(QKeySequence("Ctrl+."));
    action_cancel_->setEnabled(false);

    // --- View Menu ---
    QMenu *viewMenu = menuBar()->addMenu(tr("&View"));
    
    action_refresh_ = viewMenu->addAction(tr("&Refresh Manifest"), this, [this]() {
        if (!current_run_dir_.isEmpty() && job_controller_->api()) {
            manifest_model_->loadFromRun(current_run_dir_.toStdString(), *job_controller_->api());
            refreshStats(); refreshScopeTree(); updateInspector();
        }
    });
    action_refresh_->setShortcut(QKeySequence("Ctrl+R"));
    
    viewMenu->addSeparator();
    
    QMenu *themeMenu = viewMenu->addMenu(tr("&Theme"));
    auto *themeGroup = new QActionGroup(this);
    themeGroup->setExclusive(true);
    for (const QString &id : theme::ids()) {
        QAction *action = themeMenu->addAction(QString::fromLatin1(theme::byId(id).title));
        action->setCheckable(true);
        action->setChecked(id == QString::fromLatin1(theme::current().id));
        themeGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, id]() { applyTheme(id); });
    }

    // --- Tools Menu ---
    QMenu *toolsMenu = menuBar()->addMenu(tr("&Tools"));
    action_audit_ = toolsMenu->addAction(tr("&Audit Image..."), this, &MainWindow::onAuditImage);
    action_audit_->setToolTip(tr("List inconsistencies in the superblocks, backup roots and root tree"));
    action_results_ = toolsMenu->addAction(tr("Recovered &Files Table..."), this, &MainWindow::onShowResults);
    toolsMenu->addSeparator();
    action_seal_ = toolsMenu->addAction(tr("&Seal Run"), this, &MainWindow::onSealRun);
    action_verify_seal_ = toolsMenu->addAction(tr("&Verify Seal"), this, &MainWindow::onVerifySeal);
    toolsMenu->addAction(tr("New Signing &Key..."), this, [this]() {
        const QString priv = QFileDialog::getSaveFileName(this, tr("Save private key as"), QStringLiteral("signing.key"),
                                                          tr("PEM key (*.key *.pem)"));
        if (priv.isEmpty()) return;
        const QString pub = priv + QStringLiteral(".pub");
        auto r = job_controller_->api()->generate_signing_key(priv.toStdString(), pub.toStdString());
        if (!bfr::gui::is_success(r)) {
            const auto &e = std::get<bfr::gui::GuiError>(r);
            QMessageBox::warning(this, tr("Signing key"), QString::fromStdString(e.message + "\n" + e.details));
            return;
        }
        QMessageBox::information(this, tr("Signing key"), tr("Saved.\n\nPrivate: %1 (keep secret)\nPublic: %2").arg(priv, pub));
    });
    action_compare_ = toolsMenu->addAction(tr("&Compare Runs..."), this, &MainWindow::onCompareRuns);
    toolsMenu->addSeparator();
    toolsMenu->addAction(tr("Open Run &Folder"), this, [this]() {
        if (!current_run_dir_.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(current_run_dir_));
    });

    // --- Help Menu ---
    QMenu *helpMenu = menuBar()->addMenu(tr("&Help"));
    helpMenu->addAction(tr("&Website"), this, []() { QDesktopServices::openUrl(QUrl(QString::fromLatin1(branding::kWebsite))); });
    helpMenu->addAction(tr("&Report an Issue"), this, []() {
        QDesktopServices::openUrl(QUrl(QString::fromLatin1(branding::kRepository) + "/issues"));
    });
    helpMenu->addSeparator();
#ifdef BFR_UPDATE_CHECK
    helpMenu->addAction(tr("Check for &Updates..."), this, [this]() {
        AboutDialog::openUpdates(this);
    });
#endif
    helpMenu->addAction(tr("&Support Development..."), this, [this]() {
        AboutDialog::openSupport(this);
    });
    helpMenu->addSeparator();
    action_about_ = helpMenu->addAction(tr("&About"), this, &MainWindow::onAbout);
}

void MainWindow::setupStatusBar() {
    {
        auto *mark = new QLabel(statusBar());
        mark->setPixmap(QIcon(QStringLiteral(":/icons/icon.png")).pixmap(QSize(16, 16), devicePixelRatioF()));
        mark->setFixedSize(16, 16);
        mark->setScaledContents(true);
        statusBar()->addPermanentWidget(mark);  // not hidden by status messages
    }
    statusBar()->showMessage(tr("Ready"));
}

void MainWindow::connectSignals() {
    connect(btn_open_image_, &QToolButton::clicked, this, &MainWindow::onOpenImage);
    connect(btn_scan_, &QToolButton::clicked, this, &MainWindow::onNewScan);
    connect(btn_recover_, &QToolButton::clicked, this, &MainWindow::onRecoverSelected);
    connect(btn_extract_, &QToolButton::clicked, this, &MainWindow::onExtractSelected);
    connect(btn_verify_, &QToolButton::clicked, this, &MainWindow::onVerifySelected);

    connect(clear_log_btn_, &QToolButton::clicked, this, [this]() {
        if (log_viewer_) {
            if (auto *te = log_viewer_->findChild<QTextEdit*>()) {
                te->clear();
            }
        }
    });

    connect(breadcrumb_path_, &QPushButton::clicked, this, [this]() {
        if (scope_tree_ && scope_tree_->topLevelItemCount() > 0) {
            scope_tree_->setCurrentItem(scope_tree_->topLevelItem(0));
        }
    });

    connect(job_controller_.get(), &JobController::stateChanged, this, &MainWindow::onJobStateChanged);
    connect(job_controller_.get(), &JobController::progressUpdated, this, &MainWindow::onJobProgress);
    connect(job_controller_.get(), &JobController::completed, this, &MainWindow::onJobCompleted);

    connect(search_box_, &QLineEdit::textChanged, this, &MainWindow::onFilterTextChanged);
    connect(hex_ascii_btn_, &QToolButton::toggled, this, &MainWindow::renderHex);
    connect(scope_tree_, &QTreeWidget::currentItemChanged, this, &MainWindow::onScopeSelectionChanged);

    auto wireSelection = [this]() {
        if (auto *tv = file_browser_->findChild<QTreeView*>()) {
            connect(tv->selectionModel(), &QItemSelectionModel::selectionChanged,
                    this, &MainWindow::onManifestSelectionChanged, Qt::UniqueConnection);
            connect(tv, &QTreeView::customContextMenuRequested,
                    this, &MainWindow::onManifestContextMenu, Qt::UniqueConnection);
        }
    };
    wireSelection();
    connect(manifest_model_, &QAbstractItemModel::modelReset, this, [this, wireSelection]() {
        wireSelection();
        refreshStats();
        refreshScopeTree();
        updateInspector();
    });

    if (copy_inode_btn_) {
        connect(copy_inode_btn_, &QToolButton::clicked, this, [this]() {
            if (meta_inode_->text() != "-") QGuiApplication::clipboard()->setText(meta_inode_->text());
        });
    }
    if (copy_checksum_btn_) {
        connect(copy_checksum_btn_, &QToolButton::clicked, this, [this]() {
            if (meta_checksum_->text() != "-" && meta_checksum_->text() != "n/a") 
                QGuiApplication::clipboard()->setText(meta_checksum_->text());
        });
    }
}

void MainWindow::setWorkspaceActive(bool active) {
    updateWelcome();
    const bool has_image = job_controller_->api() && job_controller_->api()->has_open_image();
    const bool has_run = !current_run_dir_.isEmpty();
    btn_scan_->setEnabled(active && has_image);
    btn_recover_->setEnabled(active && has_image);
    btn_extract_->setEnabled(active && has_run);
    btn_verify_->setEnabled(active && has_run);
    action_scan_->setEnabled(active && has_image);
    action_recover_->setEnabled(active && has_image);
    action_extract_->setEnabled(active && has_run);
    action_verify_->setEnabled(active && has_run);
    if (action_audit_) action_audit_->setEnabled(active && has_image);
}

void MainWindow::setJobRunning(bool running) {
    const bool idle = !running;
    const bool has_image = idle && job_controller_->api() && job_controller_->api()->has_open_image();
    const bool has_run = idle && !current_run_dir_.isEmpty();

    action_cancel_->setEnabled(running);

    // Menus and shortcuts stay reachable under the busy overlay, so lock them too.
    btn_open_image_->setEnabled(idle);
    action_open_image_->setEnabled(idle);
    action_open_run_->setEnabled(idle);
    if (recentRunsMenu_) recentRunsMenu_->setEnabled(idle);
    action_close_run_->setEnabled(has_run);
    action_delete_run_->setEnabled(has_run);

    btn_scan_->setEnabled(has_image);
    btn_recover_->setEnabled(has_image);
    action_scan_->setEnabled(has_image);
    action_recover_->setEnabled(has_image);
    if (action_audit_) action_audit_->setEnabled(has_image);

    btn_extract_->setEnabled(has_run);
    btn_verify_->setEnabled(has_run);
    action_extract_->setEnabled(has_run);
    action_verify_->setEnabled(has_run);
}

void MainWindow::openImage(const QString &path) {
    auto *api = job_controller_->api();
    bfr::gui::ImageSelection selection;
    auto result = api->open_image(path.toStdString(), selection);

    if (!bfr::gui::is_success(result) && std::get<bfr::gui::GuiError>(result).code == 1006) {
        const QString parent = QFileDialog::getOpenFileName(this, tr("Select the parent disk"),
            QFileInfo(path).absolutePath(), tr("VirtualBox or VMware disk (*.vdi *.vmdk);;All files (*)"));
        if (parent.isEmpty()) return;
        selection.vdi_parent = parent.toStdString();
        result = api->open_image(path.toStdString(), selection);
    }
    if (!bfr::gui::is_success(result) && std::get<bfr::gui::GuiError>(result).code == 1004) {
        auto layout = api->inspect_image(path.toStdString(), selection.vdi_parent, selection.vdi_layer);
        if (!bfr::gui::is_success(layout)) {
            const auto err = std::get<bfr::gui::GuiError>(layout);
            QMessageBox::critical(this, tr("Open image failed"), QString::fromStdString(err.message + "\n" + err.details));
            return;
        }
        QStringList items;
        QList<int> indexes;
        for (const auto &p : bfr::gui::get_value(layout).partitions) {
            if (!p.btrfs) continue;
            items << QString("[%1] offset %2 · %3 · label '%4'")
                         .arg(p.index).arg(p.offset).arg(formatBytes(p.length))
                         .arg(QString::fromStdString(p.btrfs_label));
            indexes << p.index;
        }
        bool ok = false;
        const QString picked = QInputDialog::getItem(this, tr("Choose a btrfs volume"),
            tr("This image holds several btrfs volumes. Which one?"), items, 0, false, &ok);
        if (!ok) return;
        selection.partition = indexes.value(items.indexOf(picked));
        result = api->open_image(path.toStdString(), selection);
    }

    if (bfr::gui::is_success(result) && bfr::gui::get_value(result).layers.size() > 1) {
        QStringList layers;
        for (const auto &l : bfr::gui::get_value(result).layers) layers << QString::fromStdString(l);
        for (int i = 0; i < layers.size(); ++i) layers[i] = QString("%1 · %2").arg(i).arg(layers[i]);
        bool ok = false;
        const QString picked = QInputDialog::getItem(this, tr("Snapshot layer"),
            tr("Layer to recover from (0 = newest):"), layers, 0, false, &ok);
        if (!ok) return;
        const int layer = layers.indexOf(picked);
        if (layer > 0) {
            selection.vdi_layer = static_cast<unsigned>(layer);
            result = api->open_image(path.toStdString(), selection);
        }
    }

    if (bfr::gui::is_success(result)) {
        // A run left open belongs to the previous image (its files stay on disk).
        if (!current_run_dir_.isEmpty()) onCloseRun();
        current_image_path_ = path;
        const auto &info = bfr::gui::get_value(result);
        source_value_->setText(QFileInfo(path).fileName() + " (Read-only)");
        QString region = QString("Btrfs · %1").arg(formatBytes(info.size_bytes));
        if (info.container != "raw") region += QString(" · %1").arg(QString::fromStdString(info.container).toUpper());
        if (info.region_offset != 0) region += QString(" · partition at %1").arg(info.region_offset);
        fs_value_->setText(region);
        setWorkspaceActive(true);
        statusBar()->showMessage(tr("Image opened: ") + path, STATUS_MESSAGE_DURATION);
        log_viewer_->appendLog(QString("[image] Opened %1 (%2, region at offset %3, %4)")
            .arg(path, QString::fromStdString(info.container)).arg(info.region_offset).arg(formatBytes(info.size_bytes)));
        // Show the next step straight away. If cancelled, Scan and Recover stay available.
        QTimer::singleShot(0, this, &MainWindow::onNewScan);
    } else {
        const auto err = std::get<bfr::gui::GuiError>(result);
        QMessageBox::critical(this, tr("Open image failed"), QString::fromStdString(err.message + "\n" + err.details));
    }
}

void MainWindow::loadRun(const QString &path) {
    current_run_dir_ = path;
    action_close_run_->setEnabled(true);
    action_delete_run_->setEnabled(true);
    run_value_->setText(QFileInfo(path).fileName());
    updateContext(path);
    addRecentRun(path);
    loadTags();
    updateWelcome();
    job_controller_->startLoadRun(path.toStdString());
}

void MainWindow::onOpenImage() {
    const QString path = QFileDialog::getOpenFileName(this, tr("Open Disk Image"), {}, tr("Disk Images (*.img *.raw *.dd *.E01 *.e01 *.vdi *.vmdk);;All Files (*)"));
    if (!path.isEmpty()) openImage(path);
}

void MainWindow::onOpenRun() {
    const QString path = QFileDialog::getExistingDirectory(this, tr("Open Run Directory"));
    if (!path.isEmpty()) loadRun(path);
}

void MainWindow::onCloseRun() {
    saveTags();
    tags_.clear();
    current_run_dir_.clear();
    manifest_model_->clear();
    run_value_->setText("-");
    scope_value_->setText("-");
    action_close_run_->setEnabled(false);
    action_delete_run_->setEnabled(false);
    updateContext();
    updateInspector();
    updateWelcome();
    for (auto *b : {btn_extract_, btn_verify_}) b->setEnabled(false);
    action_extract_->setEnabled(false);
    action_verify_->setEnabled(false);
    statusBar()->showMessage(tr("Run closed (its files are kept on disk)"), STATUS_MESSAGE_DURATION);
}

void MainWindow::onDeleteRun() {
    if (current_run_dir_.isEmpty()) return;
    const QString dir = current_run_dir_;
    // Only folders that look like a run are ever deleted.
    if (!QFileInfo::exists(dir + "/manifest.txt")) {
        QMessageBox::warning(this, tr("Not a run"), tr("%1 has no manifest, so it is not deleted.").arg(dir));
        return;
    }
    const auto answer = QMessageBox::question(
        this, tr("Delete run folder"),
        tr("Permanently delete this run folder and everything in it (scan data, recovered files, notes)?\n\n%1\n\nThe image itself is not touched.").arg(dir),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) return;

    onCloseRun();
    if (!QDir(dir).removeRecursively()) {
        QMessageBox::warning(this, tr("Delete failed"), tr("Some files in %1 could not be removed.").arg(dir));
    }
    updateRecentRunsMenu();
}

QString MainWindow::createRunDirectory() {
    QSettings settings;
    const QString start = settings.value("workspaceDir", QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString();
    const QString parent = QFileDialog::getExistingDirectory(this, tr("Choose a workspace folder (a new run folder is created inside it)"), start);
    if (parent.isEmpty()) return {};
    settings.setValue("workspaceDir", parent);

    const QString stem = QFileInfo(current_image_path_).completeBaseName();
    const QString name = (stem.isEmpty() ? QStringLiteral("run") : stem) + "-" +
                         QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    const QString dir = QDir(parent).filePath(name);
    if (!QDir().mkpath(dir)) {
        QMessageBox::warning(this, tr("Cannot create run folder"), tr("Could not create %1").arg(dir));
        return {};
    }
    return dir;
}

void MainWindow::onNewScan() {
    if (!job_controller_->api() || !job_controller_->api()->has_open_image()) {
        QMessageBox::warning(this, tr("No image"), tr("Open an image first."));
        return;
    }
    ScanConfigResult cfg;
    if (!chooseScanConfiguration(&cfg, /*preferDeep=*/false)) return;
    const QString dest = createRunDirectory();
    if (dest.isEmpty()) return;

    if (cfg.is_deep_recovery) startDeepRecovery(dest, cfg);
    else startStandardScan(dest, cfg);
}

void MainWindow::onRecoverSelected() {
    if (!job_controller_->api() || !job_controller_->api()->has_open_image()) {
        QMessageBox::warning(this, tr("No image"), tr("Open an image first."));
        return;
    }
    ScanConfigResult cfg;
    if (!chooseScanConfiguration(&cfg, /*preferDeep=*/true)) return;
    const QString dest = createRunDirectory();
    if (dest.isEmpty()) return;
    startDeepRecovery(dest, cfg);
}

bool MainWindow::chooseScanConfiguration(ScanConfigResult *out, bool preferDeep) {
    auto *api = job_controller_->api();
    auto rootsResult = api->get_available_roots();
    
    if (!bfr::gui::is_success(rootsResult)) {
        const auto err = std::get<bfr::gui::GuiError>(rootsResult);
        QMessageBox::warning(this, tr("Cannot enumerate subvolumes"),
            QString::fromStdString(err.message + "\n\nFalling back to default root 5."));
        out->target_root_id = 5;
        out->target_generation = std::nullopt;
        out->is_deep_recovery = preferDeep;
        return true;
    }
    
    const auto &roots = bfr::gui::get_value(rootsResult);
    if (roots.empty()) {
        QMessageBox::warning(this, tr("No subvolumes found"),
            tr("The image does not contain any readable Btrfs subvolumes."));
        return false;
    }
    
    ScanConfigDialog dialog(roots, this);
    if (preferDeep) dialog.preselectDeepRecovery();
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    
    *out = dialog.getConfiguration();
    return true;
}

void MainWindow::startStandardScan(const QString &runDir, const ScanConfigResult &cfg) {
    bfr::gui::ScanRequest request;
    request.run_directory = runDir.toStdString();
    request.fs_root_id = cfg.target_root_id;
    request.hash_mode = cfg.hash_mode;
    request.enumerate_files = !cfg.no_files;
    request.build_block_inventory = !cfg.no_blocks;
    
    tags_.clear();  // tags belong to the previous run
    current_run_dir_ = runDir;
    action_close_run_->setEnabled(true);
    action_delete_run_->setEnabled(true);
    addRecentRun(runDir);
    run_value_->setText(QFileInfo(runDir).fileName());
    scope_value_->setText(QString("Root %1 · Latest").arg(cfg.target_root_id));
    
    job_controller_->startScan(request);
}

void MainWindow::startDeepRecovery(const QString &runDir, const ScanConfigResult &cfg) {
    bfr::gui::RecoverRequest request;
    request.run_directory = runDir.toStdString();
    request.fs_root_id = cfg.target_root_id;
    request.all_generations = cfg.all_generations;
    request.generation = cfg.target_generation;
    request.find_deleted = cfg.sweep_stale_leaves;
    request.include_snapshots = cfg.include_snapshots;
    request.min_confidence = cfg.min_confidence;
    request.extract = cfg.extract_files;
    request.allow_overwrite = false;
    request.kind = cfg.recover_kind;
    request.include_paths = cfg.include_paths;
    request.exclude_paths = cfg.exclude_paths;
    request.output_directory = cfg.output_directory;
    
    tags_.clear();  // tags belong to the previous run
    current_run_dir_ = runDir;
    action_close_run_->setEnabled(true);
    action_delete_run_->setEnabled(true);
    addRecentRun(runDir);
    run_value_->setText(QFileInfo(runDir).fileName());
    
    QString scopeText = QString("Root %1").arg(cfg.target_root_id);
    if (cfg.target_generation.has_value()) {
        scopeText += QString(" · Gen %1").arg(*cfg.target_generation);
    } else if (cfg.all_generations) {
        scopeText += " · All Generations";
    } else {
        scopeText += " · Latest";
    }
    scope_value_->setText(scopeText);
    
    job_controller_->startRecover(request);
}

void MainWindow::onExtractSelected() {
    if (current_run_dir_.isEmpty()) { QMessageBox::warning(this, tr("No run"), tr("Open or scan a run first.")); return; }
    const QStringList selected = selectedManifestPaths();
    std::vector<std::string> paths;
    paths.reserve(static_cast<size_t>(selected.size()));
    for (const QString& p : selected) paths.push_back(p.toStdString());

    bfr::gui::ExtractionPolicy policy;
    policy.destination_dir = (current_run_dir_ + "/extracted").toStdString();
    policy.btrfs_restore_path = job_controller_->api()->find_btrfs_restore();
    policy.overwrite_existing = extract_settings_.allowOverwrite;
    policy.dry_run = extract_settings_.dryRun;

    job_controller_->startExtract(current_run_dir_.toStdString(), policy, paths);
    if (paths.empty()) log_viewer_->appendLog(tr("[extract] Extracting all extractable entries..."));
    else log_viewer_->appendLog(tr("[extract] Extracting %1 selected entr%2...").arg(paths.size()).arg(paths.size() == 1 ? "y" : "ies"));
}

void MainWindow::onVerifySelected() {
    if (current_run_dir_.isEmpty()) { QMessageBox::warning(this, tr("No run"), tr("Open or scan a run first.")); return; }
    const QStringList selected = selectedManifestPaths();
    std::vector<std::string> paths;
    paths.reserve(static_cast<size_t>(selected.size()));
    for (const QString& p : selected) paths.push_back(p.toStdString());
    job_controller_->startVerify(current_run_dir_.toStdString(), paths);
    if (paths.empty()) log_viewer_->appendLog(tr("[verify] Verifying every extracted entry..."));
    else log_viewer_->appendLog(tr("[verify] Verifying %1 selected entr%2...").arg(paths.size()).arg(paths.size() == 1 ? "y" : "ies"));
}

void MainWindow::onCancelJob() { job_controller_->cancel(); }

void MainWindow::onAbout() {
    AboutDialog dialog(this);
    dialog.exec();
}

void MainWindow::onAuditImage() {
    auto *api = job_controller_->api();
    if (!api || !api->has_open_image()) {
        QMessageBox::information(this, tr("Audit"), tr("Open an image first."));
        return;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto result = api->audit_image();
    QApplication::restoreOverrideCursor();
    if (!bfr::gui::is_success(result)) {
        QMessageBox::warning(this, tr("Audit"), QString::fromStdString(std::get<bfr::gui::GuiError>(result).message));
        return;
    }
    auto *list = new QListWidget();
    int warnings = 0;
    for (const auto &entry : bfr::gui::get_value(result)) {
        const QString tone = QString::fromStdString(entry.severity) == "warning" ? "warning"
                           : QString::fromStdString(entry.severity) == "notice" ? "muted" : "success";
        auto *item = new QListWidgetItem(QString::fromStdString(entry.text));
        item->setForeground(QColor(theme::toneColor(tone)));
        item->setToolTip(QString::fromStdString(entry.code));
        list->addItem(item);
        if (entry.severity == "warning") ++warnings;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Audit"));
    dialog.resize(720, 380);
    auto *v = new QVBoxLayout(&dialog);
    auto *note = new QLabel(warnings == 0 ? tr("Nothing unusual found.") : tr("%1 warning(s).").arg(warnings));
    note->setProperty("tone", warnings == 0 ? QStringLiteral("success") : QStringLiteral("warning"));
    v->addWidget(note);
    v->addWidget(list, 1);
    auto *foot = new QLabel(tr("These are observations, not conclusions."));
    foot->setProperty("tone", QStringLiteral("muted"));
    v->addWidget(foot);
    auto *close = new QPushButton(tr("Close"));
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    v->addWidget(close, 0, Qt::AlignRight);
    dialog.exec();
}

void MainWindow::onShowResults() {
    if (current_run_dir_.isEmpty()) {
        QMessageBox::information(this, tr("Recovered files"), tr("Open or recover a run first."));
        return;
    }
    auto result = job_controller_->api()->load_recovery(current_run_dir_.toStdString());
    if (!bfr::gui::is_success(result)) {
        QMessageBox::information(this, tr("Recovered files"), tr("This run has no recovery results yet."));
        return;
    }
    RecoveryResultsDialog dialog(bfr::gui::get_value(result), current_run_dir_, this);
    dialog.exec();
}

void MainWindow::onSealRun() {
    if (current_run_dir_.isEmpty()) {
        QMessageBox::information(this, tr("Seal"), tr("Open a run first."));
        return;
    }
    // Optional signing key: Cancel seals with digests only.
    const QString key = QFileDialog::getOpenFileName(this, tr("Signing key (Cancel = no signature)"),
        QString(), tr("PEM key (*.pem *.key);;All files (*)"));
    auto result = job_controller_->api()->seal_run(current_run_dir_.toStdString(), key.toStdString());
    if (!bfr::gui::is_success(result)) {
        QMessageBox::warning(this, tr("Seal"), QString::fromStdString(std::get<bfr::gui::GuiError>(result).message));
        return;
    }
    const auto &info = bfr::gui::get_value(result);
    log_viewer_->appendLog(tr("[seal] %1 files, %2").arg(info.files).arg(QString::fromStdString(info.digest)));
    QMessageBox::information(this, tr("Seal"),
        info.key_id.empty() ? tr("Sealed %1 files.\n\nUnsigned: detects changes only.").arg(info.files)
                            : tr("Sealed and signed %1 files.\n\nKey %2").arg(info.files).arg(QString::fromStdString(info.key_id)));
}

void MainWindow::onVerifySeal() {
    if (current_run_dir_.isEmpty()) {
        QMessageBox::information(this, tr("Seal"), tr("Open a run first."));
        return;
    }
    auto result = job_controller_->api()->verify_seal(current_run_dir_.toStdString());
    if (bfr::gui::is_success(result) && bfr::gui::get_value(result).signature == bfr::gui::SealSignatureState::NoKey) {
        const QString pub = QFileDialog::getOpenFileName(this, tr("Signed run: select the public key"),
            QString(), tr("PEM key (*.pem *.pub);;All files (*)"));
        if (!pub.isEmpty()) result = job_controller_->api()->verify_seal(current_run_dir_.toStdString(), pub.toStdString());
    }
    if (!bfr::gui::is_success(result)) {
        QMessageBox::warning(this, tr("Seal"), QString::fromStdString(std::get<bfr::gui::GuiError>(result).message));
        return;
    }
    const auto &info = bfr::gui::get_value(result);
    using SG = bfr::gui::SealSignatureState;
    const QString sig = info.signature == SG::Valid ? tr("\nSignature valid.")
                      : info.signature == SG::Invalid ? tr("\nSIGNATURE INVALID.")
                      : info.signature == SG::NoKey ? tr("\nSigned; not verified (no key).") : QString();
    if (info.state == bfr::gui::SealState::Intact) {
        if (info.signature == SG::Invalid) QMessageBox::warning(this, tr("Seal"), tr("Files intact.") + sig);
        else QMessageBox::information(this, tr("Seal"), tr("Intact. %1 files unchanged since sealing.").arg(info.files) + sig);
    } else if (info.state == bfr::gui::SealState::Broken) {
        QMessageBox::warning(this, tr("Seal"), tr("Broken. Files in this run differ from what was sealed.") + sig);
    } else {
        QMessageBox::information(this, tr("Seal"), tr("This run has not been sealed."));
    }
}

void MainWindow::onCompareRuns() {
    if (current_run_dir_.isEmpty()) {
        QMessageBox::information(this, tr("Compare"), tr("Open a run first, then pick the run to compare with."));
        return;
    }
    const QString other = QFileDialog::getExistingDirectory(this, tr("Run to compare with"), QFileInfo(current_run_dir_).absolutePath());
    if (other.isEmpty()) return;
    auto result = job_controller_->api()->compare_runs(current_run_dir_.toStdString(), other.toStdString());
    if (!bfr::gui::is_success(result)) {
        QMessageBox::warning(this, tr("Compare"), QString::fromStdString(std::get<bfr::gui::GuiError>(result).message));
        return;
    }
    const auto &rows = bfr::gui::get_value(result);
    auto *table = new QTableWidget(static_cast<int>(rows.size()), 4);
    table->setHorizontalHeaderLabels({tr("Change"), tr("Path"), tr("Tier"), tr("Size")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    int row = 0;
    for (const auto &r : rows) {
        const QString change = QString::fromStdString(r.change);
        auto *c = new QTableWidgetItem(change == "added" ? tr("Added") : change == "removed" ? tr("Removed") : tr("Changed"));
        c->setForeground(QColor(theme::toneColor(change == "added" ? "success" : change == "removed" ? "error" : "warning")));
        table->setItem(row, 0, c);
        table->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(r.path)));
        table->setItem(row, 2, new QTableWidgetItem(QString::fromStdString(r.tier_a) + (r.tier_a.empty() || r.tier_b.empty() ? "" : " → ") + QString::fromStdString(r.tier_b)));
        table->setItem(row, 3, new QTableWidgetItem(formatBytes(change == "added" ? r.size_b : r.size_a)));
        ++row;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Compare runs"));
    dialog.resize(820, 440);
    auto *v = new QVBoxLayout(&dialog);
    auto *head = new QLabel(tr("%1  →  %2").arg(QFileInfo(current_run_dir_).fileName(), QFileInfo(other).fileName()));
    head->setProperty("tone", QStringLiteral("muted"));
    v->addWidget(head);
    if (rows.empty()) v->addWidget(new QLabel(tr("No differences in the recovery records.")));
    v->addWidget(table, 1);
    auto *close = new QPushButton(tr("Close"));
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    v->addWidget(close, 0, Qt::AlignRight);
    dialog.exec();
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event) {
    if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *event) {
    const auto urls = event->mimeData()->urls();
    if (urls.isEmpty() || !urls.first().isLocalFile()) return;
    const QString path = urls.first().toLocalFile();
    if (job_controller_->isRunning()) return;
    if (QFileInfo(path).isDir()) {
        if (QFileInfo::exists(path + "/manifest.txt")) loadRun(path);
        else QMessageBox::information(this, tr("Drop"), tr("That folder is not a run."));
    } else {
        openImage(path);
    }
}

void MainWindow::updateWelcome() {
    const bool empty = current_run_dir_.isEmpty() && current_image_path_.isEmpty();
    welcome_->setVisible(empty);
    vertical_splitter_->setVisible(!empty);
}

void MainWindow::onManifestContextMenu(const QPoint &pos) {
    auto *tv = file_browser_->findChild<QTreeView*>();
    if (!tv) return;
    
    const QModelIndex index = tv->indexAt(pos);
    if (!index.isValid()) return;
    
    QMenu menu(this);
    menu.addAction(tr("Extract Selected"), this, &MainWindow::onExtractSelected);
    menu.addAction(tr("Verify Selected"), this, &MainWindow::onVerifySelected);
    menu.addSeparator();
    menu.addAction(tr("Copy Path"), this, &MainWindow::onCopySelectedPaths);
    menu.addSeparator();
    menu.addAction(tr("Add Tag / Note..."), this, &MainWindow::onTagSelected);
    menu.addAction(tr("Clear Tag"), this, &MainWindow::onClearTag);
    
    menu.exec(tv->mapToGlobal(pos));
}

void MainWindow::onCopySelectedPaths() {
    const QStringList paths = selectedManifestPaths();
    if (paths.isEmpty()) return;
    QGuiApplication::clipboard()->setText(paths.join("\n"));
    statusBar()->showMessage(tr("Copied %1 path(s) to clipboard").arg(paths.size()), STATUS_MESSAGE_DURATION);
}

void MainWindow::onTagSelected() {
    const QStringList paths = selectedManifestPaths();
    if (paths.isEmpty()) {
        QMessageBox::information(this, tr("No Selection"), tr("Select one or more files to tag."));
        return;
    }
    
    bool ok = false;
    QString tag = QInputDialog::getText(this, tr("Add Tag"),
        tr("Enter a note for the selected file(s):"), QLineEdit::Normal,
        tagFor(paths.first()), &ok);
    
    if (!ok || tag.isEmpty()) return;
    
    for (const QString &path : paths) {
        tags_[path] = tag;
    }
    saveTags();
    updateInspector();
    statusBar()->showMessage(tr("Tagged %1 file(s)").arg(paths.size()), STATUS_MESSAGE_DURATION);
}

void MainWindow::onClearTag() {
    const QStringList paths = selectedManifestPaths();
    if (paths.isEmpty()) return;
    
    for (const QString &path : paths) {
        tags_.remove(path);
    }
    saveTags();
    updateInspector();
    statusBar()->showMessage(tr("Cleared tags from %1 file(s)").arg(paths.size()), STATUS_MESSAGE_DURATION);
}

void MainWindow::onJobStateChanged(bfr::gui::JobState state, const QString &message) {
    const bool running = state == bfr::gui::JobState::Running || state == bfr::gui::JobState::Queued ||
                         state == bfr::gui::JobState::Completing;
    statusBar()->showMessage(message, STATUS_MESSAGE_DURATION);
    engine_value_->setText(running ? tr("Running") : tr("Idle"));
    log_viewer_->appendLog(message);
    setJobRunning(running);
    theme::setTone(engine_status_dot_, running ? "warning" : "success");
    if (running && !overlay_->isVisible()) overlay_->start(message.isEmpty() ? tr("Working") : message);
    // The engine reports 100% before it has written the catalog and run files: show that
    // phase as "Finalizing" instead of a bar parked at 100%.
    if (state == bfr::gui::JobState::Completing) overlay_->setProgress(tr("Finalizing…"), -1.0);
    if (!running) overlay_->stop();
}

void MainWindow::onJobProgress(const bfr::gui::JobProgress &progress) {
    const QString msg = QString::fromStdString(progress.message);
    double percent = progress.total > 0 ? progress.percentage : -1.0;
    if (percent >= 100.0) percent = -1.0;   // work is done; the run is being finalized
    overlay_->setProgress(percent < 0.0 && progress.total > 0 ? tr("Finalizing…") : msg, percent);
    statusBar()->showMessage(percent >= 0 ? QString("%1% — %2").arg(static_cast<int>(percent + 0.5)).arg(msg) : msg,
                             STATUS_MESSAGE_DURATION);
}

void MainWindow::showRecoverySummary(const bfr::gui::RecoverySummary &summary) {
    for (const auto &file : summary.files) {
        log_viewer_->appendLog(QString("[recover] %1 %2 (%3, %4)")
                                   .arg(QString::fromStdString(file.tier),
                                        QString::fromStdString(file.path),
                                        QString::fromStdString(file.kind),
                                        QString::fromStdString(file.data_state)));
    }
    for (const auto &warning : summary.warnings) {
        log_viewer_->appendLog(QString("[recover] warning: %1").arg(QString::fromStdString(warning)));
    }

    if (!summary.files.empty()) {
        RecoveryResultsDialog dialog(summary, current_run_dir_, this);
        dialog.exec();
        return;
    }
    QString text = tr("No candidates were found in subvolume tree %1.\n").arg(summary.root_id);
    if (summary.filtered_out > 0) {
        text += tr("%1 were found but hidden by the kind/path filters.\n").arg(summary.filtered_out);
    }
    if (!summary.complete) text += tr("The run was not complete; see the log for warnings.\n");
    if (!summary.record_path.empty()) text += tr("Record: %1").arg(QString::fromStdString(summary.record_path));
    QMessageBox::information(this, tr("Recovery finished"), text);
}

void MainWindow::onJobCompleted(const bfr::gui::JobResult &result) {
    setJobRunning(false);
    overlay_->stop();
    engine_value_->setText(tr("Idle"));
    theme::setTone(engine_status_dot_, "success");

    if (result.final_state == bfr::gui::JobState::Failed && result.error.has_value()) {
        QMessageBox::critical(this, tr("Job failed"), QString::fromStdString(result.error->message + "\n" + result.error->details));
        statusBar()->showMessage(tr("Failed"), STATUS_MESSAGE_DURATION);
        return;
    }
    if (result.final_state == bfr::gui::JobState::Cancelled) {
        log_viewer_->appendLog(tr("[job] Cancelled."));
        statusBar()->showMessage(tr("Cancelled"), STATUS_MESSAGE_DURATION);
        return;
    }

    if (result.recovery_result.has_value()) showRecoverySummary(*result.recovery_result);
    if (result.extraction_result.has_value()) {
        const auto &ex = *result.extraction_result;
        QMessageBox::information(this, tr("Extraction finished"),
            tr("%1 extracted, %2 failed, %3 skipped.\nSee the log for details.")
                .arg(ex.files_succeeded).arg(ex.files_failed).arg(ex.files_skipped));
    }

    if (!current_run_dir_.isEmpty() && job_controller_->api()) {
        manifest_model_->loadFromRun(current_run_dir_.toStdString(), *job_controller_->api());
        setWorkspaceActive(true);
        updateContext(current_run_dir_);
        refreshScopeTree();
        refreshStats();
        statusBar()->showMessage(tr("Run loaded: ") + current_run_dir_, STATUS_MESSAGE_DURATION);
        log_viewer_->appendLog(tr("[run] Manifest loaded: ") + current_run_dir_);
    }
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (job_controller_->isRunning()) {
        const auto res = QMessageBox::question(this, tr("Confirm Exit"),
            tr("A job is currently running. Cancel it and exit?"),
            QMessageBox::Yes | QMessageBox::No);
        if (res == QMessageBox::No) { event->ignore(); return; }
        job_controller_->cancel();
    }
    saveTags();
    QSettings settings;
    settings.setValue("window/geometry", saveGeometry());
    settings.setValue("window/mainSplitter", main_splitter_->saveState());
    settings.setValue("window/verticalSplitter", vertical_splitter_->saveState());
    event->accept();
}

void MainWindow::onManifestSelectionChanged() {
    const auto paths = selectedManifestPaths();
    stat_selected_->setText(tr("Selected: %1 item%2").arg(paths.size()).arg(paths.size() == 1 ? "" : "s"));
    updateInspector();
}

void MainWindow::onScopeSelectionChanged(QTreeWidgetItem *current, QTreeWidgetItem *) {
    (void)current;
    file_browser_->setPathFilter(currentScopePrefix());
    refreshStats();
    updateInspector();
    
    if (breadcrumb_path_) {
        QString prefix = currentScopePrefix();
        if (prefix == "__orphan__") prefix = tr("Unresolved / Orphaned");
        breadcrumb_path_->setText(prefix.isEmpty() ? tr("All recovered items") : prefix);
    }
}

void MainWindow::onFilterTextChanged(const QString &text) {
    file_browser_->setNameFilter(text);
    refreshStats();
}

QString MainWindow::currentScopePrefix() const {
    auto *item = scope_tree_ ? scope_tree_->currentItem() : nullptr;
    if (!item) return {};
    return item->data(0, Qt::UserRole).toString();
}

void MainWindow::refreshStats() {
    int recoverable = 0, partial = 0, unresolved = 0;
    auto *proxy = file_browser_ ? file_browser_->proxyModel() : nullptr;
    std::function<void(const QModelIndex&)> walk = [&](const QModelIndex &parent) {
        if (!proxy) return;
        const int rc = proxy->rowCount(parent);
        for (int r = 0; r < rc; ++r) {
            const QModelIndex pidx = proxy->index(r, 0, parent);
            const QModelIndex src = proxy->mapToSource(pidx);
            const auto *e = manifest_model_->entryAt(src);
            if (e && !e->is_directory) {
                switch (e->status) {
                    case bfr::gui::EntryStatus::Verified: recoverable++; break;
                    case bfr::gui::EntryStatus::Partial:
                    case bfr::gui::EntryStatus::Corrupted: partial++; break;
                    case bfr::gui::EntryStatus::Conflict:
                    case bfr::gui::EntryStatus::Missing:
                    case bfr::gui::EntryStatus::Unknown:
                    case bfr::gui::EntryStatus::Unverified: unresolved++; break;
                }
            }
            walk(pidx);
        }
    };
    walk(QModelIndex());
    
    if (stat_recoverable_count_) stat_recoverable_count_->setText(QString::number(recoverable));
    if (stat_partial_count_) stat_partial_count_->setText(QString::number(partial));
    if (stat_unresolved_count_) stat_unresolved_count_->setText(QString::number(unresolved));
}

void MainWindow::refreshScopeTree() {
    if (!scope_tree_) return;
    scope_tree_->clear();

    auto *root = new QTreeWidgetItem(scope_tree_, QStringList() << tr("All recovered items"));
    root->setData(0, Qt::UserRole, QString());
    root->setExpanded(true);
    QFont bold = root->font(0); bold.setBold(true); root->setFont(0, bold);

    QSet<QString> topDirs;
    bool hasOrphan = false;
    std::function<void(const QModelIndex&)> walk = [&](const QModelIndex &parent) {
        const int rc = manifest_model_->rowCount(parent);
        for (int r = 0; r < rc; ++r) {
            const QModelIndex idx = manifest_model_->index(r, 0, parent);
            const auto *e = manifest_model_->entryAt(idx);
            if (e) {
                const QString p = QString::fromStdString(e->path);
                const QString top = p.section('/', 0, 0);
                // Only folders belong in the tree, not files at the top level.
                if (!top.isEmpty() && (e->is_directory || p.contains('/'))) topDirs.insert(top);
                if (p.startsWith("orphan") || p.contains("inode_") || e->status == bfr::gui::EntryStatus::Missing)
                    hasOrphan = true;
            }
            walk(idx);
        }
    };
    walk(QModelIndex());

    QStringList sorted = topDirs.values();
    sorted.sort();
    for (const QString &d : sorted) {
        auto *item = new QTreeWidgetItem(root, QStringList() << ("📁 " + d));
        item->setData(0, Qt::UserRole, d);
    }
    if (hasOrphan) {
        auto *un = new QTreeWidgetItem(scope_tree_, QStringList() << tr("⚠ Unresolved / Orphaned"));
        un->setData(0, Qt::UserRole, QString("__orphan__"));
        un->setForeground(0, QColor(theme::toneColor("error")));
    }
    scope_tree_->setCurrentItem(root);
    
    if (breadcrumb_path_) {
        breadcrumb_path_->setText(tr("All recovered items"));
    }
}

void MainWindow::updateInspector() {
    auto *tv = file_browser_->findChild<QTreeView*>();
    if (!tv || !tv->selectionModel()) return;

    QModelIndexList indexes;
    for (const QModelIndex &i : tv->selectionModel()->selectedIndexes()) {
        if (i.column() == 0)
            indexes << i;
    }

    if (indexes.isEmpty()) {
        meta_path_->setText("-");
        meta_status_->setText("-");
        theme::setTone(meta_status_, "");
        meta_inode_->setText("-");
        meta_size_->setText("-");
        meta_generation_->setText("-");
        meta_checksum_->setText("-");
        meta_evidence_->setText("-");
        meta_tag_->setText("-");
        meta_path_->setToolTip({});
        meta_checksum_->setToolTip({});
        hex_bytes_.clear();
        hex_total_ = 0;
        hex_view_->setPlainText(tr("Select a file to view evidence preview."));
        return;
    }

    const QModelIndex proxyIndex = indexes.first();
    QModelIndex srcIndex = proxyIndex;
    if (auto *proxy = file_browser_->proxyModel()) srcIndex = proxy->mapToSource(proxyIndex);
    const auto *e = manifest_model_->entryAt(srcIndex);
    if (!e) return;

    meta_path_->setText(QString::fromStdString(e->path));
    
    QString status;
    QString tone;
    switch (e->status) {
        case bfr::gui::EntryStatus::Verified: status = tr("Recoverable (Verified)"); tone = "success"; break;
        case bfr::gui::EntryStatus::Partial: status = tr("Partial"); tone = "warning"; break;
        case bfr::gui::EntryStatus::Conflict: status = tr("Conflict"); tone = "error"; break;
        case bfr::gui::EntryStatus::Missing: status = tr("Missing / Unresolved"); tone = "error"; break;
        case bfr::gui::EntryStatus::Corrupted: status = tr("Corrupted"); tone = "error"; break;
        case bfr::gui::EntryStatus::Unverified: status = tr("Unverified"); tone = "warning"; break;
        case bfr::gui::EntryStatus::Unknown: status = tr("Unknown"); tone = "muted"; break;
    }
    meta_status_->setText(status);
    theme::setTone(meta_status_, tone);
    
    meta_inode_->setText(e->inode.has_value() ? QString::number(*e->inode) : "-");
    meta_size_->setText(e->is_directory ? "-" : QString("%1 bytes (%2)").arg(e->size).arg(formatBytes(e->size)));
    meta_generation_->setText(e->generation.has_value() ? QString::number(*e->generation) : "-");
    meta_checksum_->setText(e->data_checksum.has_value() ? QString::fromStdString(*e->data_checksum) : "n/a");
    meta_evidence_->setText(e->evidence_ids.empty() ? tr("Manifest record") : QString::fromStdString(e->evidence_ids.front()));
    
    meta_path_->setToolTip(meta_path_->text());
    meta_checksum_->setToolTip(meta_checksum_->text());

    const QString tag = tagFor(QString::fromStdString(e->path));
    meta_tag_->setText(tag.isEmpty() ? "-" : tag);

    hex_bytes_.clear();
    hex_total_ = 0;
    if (e->extracted && e->extracted_path.has_value()) {
        QFile f(QString::fromStdString(*e->extracted_path));
        if (f.open(QIODevice::ReadOnly)) {
            hex_total_ = static_cast<quint64>(f.size());
            hex_bytes_ = f.read(kHexPreviewBytes);
        }
    }
    renderHex();
}

void MainWindow::renderHex() {
    if (hex_bytes_.isEmpty()) {
        if (meta_path_->text() == "-") {
            hex_view_->setPlainText(tr("Select a file to view evidence preview."));
            return;
        }
        hex_view_->setPlainText(tr("No extracted copy of this file exists yet, so there are no bytes to preview."));
        return;
    }
    QString text;
    if (hex_ascii_btn_ && hex_ascii_btn_->isChecked()) {
        text.reserve(hex_bytes_.size() + hex_bytes_.size() / 96 + 16);
        for (int i = 0; i < hex_bytes_.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(hex_bytes_[i]);
            text += (c == '\n' || c == '\t' || (c >= 32 && c < 127)) ? QChar(c) : QChar('.');
        }
    } else {
        text = hexPreview(hex_bytes_);
    }
    if (hex_total_ > static_cast<quint64>(hex_bytes_.size())) {
        text += tr("\nShowing the first %1 of %2.\n").arg(formatBytes(static_cast<uint64_t>(hex_bytes_.size())), formatBytes(hex_total_));
    }
    hex_view_->setPlainText(text);
}

void MainWindow::updateContext(const QString &runDir) {
    if (!runDir.isEmpty()) run_value_->setText(QFileInfo(runDir).fileName());
    else if (run_value_->text().isEmpty()) run_value_->setText("-");

    if (!current_image_path_.isEmpty()) source_value_->setText(QFileInfo(current_image_path_).fileName() + " (Read-only)");
    else source_value_->setText(tr("No image opened"));

    if (current_run_dir_.isEmpty()) { fs_value_->setText("-"); return; }
    auto meta = job_controller_->api() ? job_controller_->api()->get_run_metadata(current_run_dir_.toStdString()) : bfr::gui::GuiResult<bfr::gui::RunMetadata>(bfr::gui::GuiError(bfr::gui::ErrorSeverity::Error,0,"no api"));
    if (bfr::gui::is_success(meta)) {
        const auto &m = bfr::gui::get_value(meta);
        current_image_path_ = QString::fromStdString(m.source_image_path);
        source_value_->setText(QFileInfo(current_image_path_).fileName() + " (Read-only)");
        fs_value_->setText(QString("Btrfs · %1 entries · %2").arg(m.total_entries).arg(QString::fromStdString(m.phase)));
    } else {
        fs_value_->setText(tr("Run loaded"));
    }
}

void MainWindow::applyTheme(const QString &name) {
    theme::apply(name);
    QSettings settings;
    settings.setValue("theme", QString::fromLatin1(theme::current().id));
}

void MainWindow::addRecentRun(const QString &path) {
    QSettings settings;
    QStringList recentRuns = settings.value(RECENT_RUNS_KEY).toStringList();
    recentRuns.removeAll(path);
    recentRuns.prepend(path);
    while (recentRuns.size() > MAX_RECENT_RUNS) {
        recentRuns.removeLast();
    }
    settings.setValue(RECENT_RUNS_KEY, recentRuns);
    updateRecentRunsMenu();
}

void MainWindow::updateRecentRunsMenu() {
    if (!recentRunsMenu_) return;
    
    recentRunsMenu_->clear();
    
    QSettings settings;
    QStringList recentRuns = settings.value(RECENT_RUNS_KEY).toStringList();
    const qsizetype before = recentRuns.size();
    recentRuns.erase(std::remove_if(recentRuns.begin(), recentRuns.end(),
                                    [](const QString &p) { return !QFileInfo::exists(p + "/manifest.txt"); }),
                     recentRuns.end());
    if (recentRuns.size() != before) settings.setValue(RECENT_RUNS_KEY, recentRuns);
    if (welcome_) welcome_->setRecentRuns(recentRuns);

    if (recentRuns.isEmpty()) {
        QAction *noRunsAction = recentRunsMenu_->addAction(tr("No recent runs"));
        noRunsAction->setEnabled(false);
        return;
    }
    
    for (const QString &run : recentRuns) {
        QAction *action = recentRunsMenu_->addAction(QFileInfo(run).fileName(), this, [this, run]() {
            loadRun(run);
        });
        action->setToolTip(run);
    }
    
    recentRunsMenu_->addSeparator();
    recentRunsMenu_->addAction(tr("Clear Recent Runs"), this, [this]() {
        QSettings settings;
        settings.setValue(RECENT_RUNS_KEY, QStringList());
        updateRecentRunsMenu();
    });
}

void MainWindow::loadTags() {
    tags_.clear();
    if (current_run_dir_.isEmpty()) return;
    
    QFile tagFile(current_run_dir_ + "/tags.ini");
    if (!tagFile.open(QFile::ReadOnly | QFile::Text)) return;
    
    QTextStream in(&tagFile);
    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        const int sep = line.indexOf('=');
        if (sep <= 0) continue;
        const QString path = line.left(sep).trimmed();
        const QString tag = line.mid(sep + 1).trimmed();
        if (!path.isEmpty() && !tag.isEmpty()) {
            tags_[path] = tag;
        }
    }
}

void MainWindow::saveTags() {
    if (current_run_dir_.isEmpty()) return;

    QFile tagFile(current_run_dir_ + "/tags.ini");
    // Still rewrite an existing file when empty, so cleared tags stay cleared.
    if (tags_.isEmpty() && !tagFile.exists()) return;
    if (!tagFile.open(QFile::WriteOnly | QFile::Text | QFile::Truncate)) return;
    
    QTextStream out(&tagFile);
    out << "# Analyst tags for Btrfs Retriever\n";
    out << "# Format: path=tag\n\n";
    for (auto it = tags_.constBegin(); it != tags_.constEnd(); ++it) {
        out << it.key() << "=" << it.value() << "\n";
    }
}

QString MainWindow::tagFor(const QString &path) const {
    return tags_.value(path);
}

QStringList MainWindow::selectedManifestPaths() const {
    return file_browser_ ? file_browser_->getSelectedPaths() : QStringList();
}

QString MainWindow::formatBytes(uint64_t bytes) {
    const char *units[] = {"B","KB","MB","GB","TB"};
    double v = static_cast<double>(bytes);
    int u = 0; while (v >= 1024.0 && u < 4) { v /= 1024.0; ++u; }
    return QString::number(v, 'f', u == 0 ? 0 : 1) + " " + units[u];
}

QString MainWindow::hexPreview(const QByteArray &data) {
    QString out;
    out.reserve(data.size() * 5 + 64);
    for (int i = 0; i < data.size(); i += 16) {
        out += QString("%1  ").arg(i, 8, 16, QChar('0')).toUpper();
        QString ascii;
        for (int j = 0; j < 16; ++j) {
            if (i + j < data.size()) {
                const unsigned char c = static_cast<unsigned char>(data[i + j]);
                out += QString("%1 ").arg(c, 2, 16, QChar('0')).toUpper();
                ascii += (c >= 32 && c < 127) ? QChar(c) : QChar('.');
            } else {
                out += "   ";
                ascii += ' ';
            }
            if (j == 7) out += " ";
        }
        out += " " + ascii + "\n";
    }
    return out;
}
