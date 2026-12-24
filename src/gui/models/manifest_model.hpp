#ifndef MANIFEST_MODEL_HPP
#define MANIFEST_MODEL_HPP

/**
 * @file manifest_model.hpp
 * @brief Qt data model for the file browser tree/table
 * 
 * This class wraps the bfr::gui::ManifestQueryResult and provides a
 * QAbstractItemModel interface for use in QTreeView or QTableView.
 * It supports hierarchical display (directories as parents) and
 * status badges.
 */

#include <QAbstractItemModel>
#include <QColor>
#include <vector>
#include <memory>
#include <string>
#include <unordered_map>

#include "bfr/gui_api.hpp"

class ManifestModel : public QAbstractItemModel {
    Q_OBJECT

public:
    explicit ManifestModel(QObject *parent = nullptr);
    ~ManifestModel() override;

    /**
     * @brief Load entries from a run directory using the GUI API
     */
    void loadFromRun(const std::string& run_directory, bfr::gui::GuiApi& api);

    /// Empty the model (no run open).
    void clear();

    // QAbstractItemModel interface
    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

    /**
     * @brief Get the underlying entry for a given index
     */
    const bfr::gui::ManifestEntry* entryAt(const QModelIndex &index) const;

private:
    struct Node {
        std::string name;
        std::string full_path;
        bool is_directory;
        bfr::gui::ManifestEntry entry_data;
        std::vector<std::unique_ptr<Node>> children;
        // Direct lookup for buildTree: paths arrive in sorted order, so this
        // turns the per-entry sibling scan into a constant-time check.
        std::unordered_map<std::string, Node*> children_by_name;
        Node *parent_node;

        Node(const std::string& n, const std::string& p, bool dir, const bfr::gui::ManifestEntry& e, Node* par)
            : name(n), full_path(p), is_directory(dir), entry_data(e), parent_node(par) {}
    };

    void buildTree(const std::vector<bfr::gui::ManifestEntry>& entries);
    Node* findOrCreateNode(Node* parent, const std::string& path_part, const std::string& full_path, bool is_dir, const bfr::gui::ManifestEntry* entry);
    
    QColor getColorForStatus(bfr::gui::EntryStatus status) const;

    std::unique_ptr<Node> root_node_;
};

#endif // MANIFEST_MODEL_HPP