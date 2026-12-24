/**
 * @file file_browser.cpp
 * @brief Implementation of the File Browser widget.
 */
#include "file_browser.hpp"
#include "../models/manifest_model.hpp"

#include <QTreeView>
#include <QLineEdit>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QItemSelectionModel>
#include <QHeaderView>
#include <QSortFilterProxyModel>
#include <QItemSelection>

namespace {
class ManifestFilterProxy : public QSortFilterProxyModel {
public:
    explicit ManifestFilterProxy(QObject *parent = nullptr) : QSortFilterProxyModel(parent) {
        setRecursiveFilteringEnabled(true);
        setFilterCaseSensitivity(Qt::CaseInsensitive);
        setFilterKeyColumn(-1);
    }
    void setPathPrefix(const QString &prefix) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
        prefix_ = prefix;
        endFilterChange();
#else
        prefix_ = prefix;
        invalidate();
#endif
    }
protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override {
        auto *m = qobject_cast<ManifestModel*>(sourceModel());
        if (!m) return true;
        const QModelIndex idx = m->index(sourceRow, 0, sourceParent);
        const auto *e = m->entryAt(idx);
        if (!e) return QSortFilterProxyModel::filterAcceptsRow(sourceRow, sourceParent);

        const QString path = QString::fromStdString(e->path);
        if (!prefix_.isEmpty() && prefix_ != "__orphan__") {
            // Show the subtree under the prefix and the ancestor chain that
            // leads to it. Descendants that match the text filter are included
            // by the base class's recursive filtering, so no recursive walk of
            // the children is needed here.
            const bool under = path == prefix_ || path.startsWith(prefix_ + "/");
            const bool ancestor = prefix_.startsWith(path + "/");
            if (!under && !ancestor) return false;
        } else if (prefix_ == "__orphan__") {
            const bool self_orphan = path.contains("inode_") || path.startsWith("orphan") ||
                                     e->status == bfr::gui::EntryStatus::Missing;
            if (!self_orphan &&
                !QSortFilterProxyModel::filterAcceptsRow(sourceRow, sourceParent)) {
                return false;
            }
        }
        return QSortFilterProxyModel::filterAcceptsRow(sourceRow, sourceParent);
    }
private:
    QString prefix_;
};
}

FileBrowser::FileBrowser(ManifestModel *model, QWidget *parent)
    : QWidget(parent), model_(model)
{
    proxy_ = new ManifestFilterProxy(this);
    proxy_->setSourceModel(model_);
    setupUi();
}

FileBrowser::~FileBrowser() = default;

void FileBrowser::setupUi() {
    QVBoxLayout *main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(0,0,0,0);
    main_layout->setSpacing(0);

    QHBoxLayout *search_layout = new QHBoxLayout();
    search_layout->setContentsMargins(10,6,10,6);
    search_box_ = new QLineEdit(this);
    search_box_->setPlaceholderText("Search files...");
    search_box_->setObjectName("searchBox");
    search_layout->addWidget(search_box_);
    main_layout->addLayout(search_layout);

    tree_view_ = new QTreeView(this);
    tree_view_->setModel(proxy_);
    tree_view_->setHeaderHidden(false);
    tree_view_->setSortingEnabled(true);
    tree_view_->setAlternatingRowColors(true);
    tree_view_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree_view_->setUniformRowHeights(true);
    tree_view_->setAllColumnsShowFocus(true);
    tree_view_->setColumnWidth(0, 320);
    tree_view_->setColumnWidth(1, 110);
    tree_view_->setColumnWidth(2, 100);
    main_layout->addWidget(tree_view_, 1);

    details_panel_ = new QGroupBox("File Details", this);
    QVBoxLayout *details_layout = new QVBoxLayout(details_panel_);
    detail_name_ = new QLabel("Name: -", details_panel_);
    detail_status_ = new QLabel("Status: -", details_panel_);
    detail_size_ = new QLabel("Size: -", details_panel_);
    detail_path_ = new QLabel("Path: -", details_panel_);
    detail_inode_ = new QLabel("Inode: -", details_panel_);
    detail_path_->setWordWrap(true);
    detail_path_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    for (auto *l : {detail_name_, detail_status_, detail_size_, detail_path_, detail_inode_}) details_layout->addWidget(l);
    details_layout->addStretch();
    main_layout->addWidget(details_panel_);

    connect(search_box_, &QLineEdit::textChanged, this, &FileBrowser::onSearchTextChanged);
    connect(tree_view_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &FileBrowser::onSelectionChanged);
}

void FileBrowser::setNameFilter(const QString &text) {
    if (search_box_->text() != text) search_box_->setText(text);
    proxy_->setFilterFixedString(text);
}

void FileBrowser::setPathFilter(const QString &prefix) {
    path_prefix_ = prefix;
    auto *p = static_cast<ManifestFilterProxy*>(proxy_);
    p->setPathPrefix(prefix);
    if (tree_view_) tree_view_->expandToDepth(1);
}

void FileBrowser::setChromeVisible(bool visible) {
    if (search_box_) search_box_->setVisible(visible);
    if (details_panel_) details_panel_->setVisible(visible);
}

void FileBrowser::onSearchTextChanged(const QString &text) {
    proxy_->setFilterFixedString(text);
}

void FileBrowser::onSelectionChanged(const QItemSelection &selected, const QItemSelection &) {
    emit selectionChanged();
    if (selected.indexes().isEmpty()) {
        detail_name_->setText("Name: -");
        detail_status_->setText("Status: -");
        detail_size_->setText("Size: -");
        detail_path_->setText("Path: -");
        detail_inode_->setText("Inode: -");
        return;
    }
    const QModelIndex proxyIndex = selected.indexes().first();
    const QModelIndex src = proxy_->mapToSource(proxyIndex);
    updateDetailsPanel(src);
}

void FileBrowser::updateDetailsPanel(const QModelIndex &index) {
    const auto* entry = model_->entryAt(index);
    if (!entry) return;

    detail_name_->setText(QString("Name: %1").arg(index.siblingAtColumn(0).data().toString()));
    detail_status_->setText(QString("Status: %1").arg(index.siblingAtColumn(1).data().toString()));
    detail_size_->setText(QString("Size: %1").arg(index.siblingAtColumn(2).data().toString()));
    detail_path_->setText(QString("Path: %1").arg(QString::fromStdString(entry->path)));
    detail_inode_->setText(entry->inode.has_value() ? QString("Inode: %1").arg(entry->inode.value()) : "Inode: -");
}

QStringList FileBrowser::getSelectedPaths() const {
    QStringList paths;
    if (!tree_view_->selectionModel()) return paths;
    const QModelIndexList selected = tree_view_->selectionModel()->selectedIndexes();
    for (const QModelIndex &pidx : selected) {
        if (pidx.column() != 0) continue;
        const QModelIndex idx = proxy_->mapToSource(pidx);
        const auto* entry = model_->entryAt(idx);
        if (entry && !entry->is_directory) {
            paths.push_back(QString::fromStdString(entry->path));
        }
    }
    paths.removeDuplicates();
    return paths;
}
