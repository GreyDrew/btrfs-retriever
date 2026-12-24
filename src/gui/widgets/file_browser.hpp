#ifndef FILE_BROWSER_HPP
#define FILE_BROWSER_HPP

/**
 * @file file_browser.hpp
 * @brief File browser widget (tree view + optional search/details) for manifest entries.
 */

#include <QWidget>
#include <QModelIndex>
#include <QItemSelection>

class QTreeView;
class QLineEdit;
class QLabel;
class QSortFilterProxyModel;

class ManifestModel;

class FileBrowser : public QWidget {
    Q_OBJECT

public:
    explicit FileBrowser(ManifestModel *model, QWidget *parent = nullptr);
    ~FileBrowser() override;

    /** Currently selected file paths (non-directory). */
    QStringList getSelectedPaths() const;

    /** Apply name/path text filter (empty = none). */
    void setNameFilter(const QString &text);
    /** Filter to paths under this prefix (empty = all). */
    void setPathFilter(const QString &prefix);
    /** Show/hide built-in search box and details panel (for embedding in custom layouts). */
    void setChromeVisible(bool visible);

    QSortFilterProxyModel* proxyModel() const { return proxy_; }

signals:
    void selectionChanged();

private slots:
    void onSearchTextChanged(const QString &text);
    void onSelectionChanged(const QItemSelection &selected, const QItemSelection &deselected);

private:
    void setupUi();
    void updateDetailsPanel(const QModelIndex &sourceIndex);

    ManifestModel *model_ = nullptr;
    QSortFilterProxyModel *proxy_ = nullptr;

    QTreeView *tree_view_ = nullptr;
    QLineEdit *search_box_ = nullptr;
    QWidget *details_panel_ = nullptr;

    QLabel *detail_name_ = nullptr;
    QLabel *detail_status_ = nullptr;
    QLabel *detail_size_ = nullptr;
    QLabel *detail_path_ = nullptr;
    QLabel *detail_inode_ = nullptr;

    QString path_prefix_;
};

#endif // FILE_BROWSER_HPP