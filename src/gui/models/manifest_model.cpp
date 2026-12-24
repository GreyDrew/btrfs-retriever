/**
 * @file manifest_model.cpp
 * @brief Implementation of the Manifest Data Model
 */

#include "manifest_model.hpp"
#include "bfr/gui_api.hpp"

#include <QBrush>
#include <QColor>

#include "../theme.hpp"
#include <QLocale>
#include <algorithm>
#include <sstream>

ManifestModel::ManifestModel(QObject *parent)
    : QAbstractItemModel(parent)
{
    root_node_ = std::make_unique<Node>(std::string(""), std::string(""), true, bfr::gui::ManifestEntry{}, nullptr);
}

ManifestModel::~ManifestModel() = default;

void ManifestModel::clear() {
    beginResetModel();
    buildTree({});
    endResetModel();
}

void ManifestModel::loadFromRun(const std::string& run_directory, bfr::gui::GuiApi& api) {
    beginResetModel();
    
    bfr::gui::ManifestFilter filter;
    filter.limit = 0; // Load all
    
    auto result = api.query_manifest(run_directory, filter);
    
    if (bfr::gui::is_success(result)) {
        const auto& query_result = bfr::gui::get_value(result);
        buildTree(query_result.entries);
    } else {
        // Handle error (maybe add an error node?)
    }
    
    endResetModel();
}

void ManifestModel::buildTree(const std::vector<bfr::gui::ManifestEntry>& entries) {
    root_node_->children.clear();
    root_node_->children_by_name.clear();
    
    // Sort entries to ensure parents are created before children
    std::vector<bfr::gui::ManifestEntry> sorted_entries = entries;
    std::sort(sorted_entries.begin(), sorted_entries.end(), 
        [](const auto& a, const auto& b) { return a.path < b.path; });

    for (const auto& entry : sorted_entries) {
        std::istringstream iss(entry.path);
        std::string part;
        std::string current_path;
        Node* current_parent = root_node_.get();
        
        while (std::getline(iss, part, '/')) {
            if (part.empty()) continue;
            
            current_path += (current_path.empty() ? "" : "/") + part;
            bool is_last = (current_path == entry.path);
            
            current_parent = findOrCreateNode(
                current_parent, 
                part, 
                current_path, 
                !is_last || entry.is_directory, 
                is_last ? &entry : nullptr
            );
        }
    }
}

ManifestModel::Node* ManifestModel::findOrCreateNode(
    Node* parent, 
    const std::string& path_part, 
    const std::string& full_path, 
    bool is_dir, 
    const bfr::gui::ManifestEntry* entry
) {
    const auto found = parent->children_by_name.find(path_part);
    if (found != parent->children_by_name.end()) {
        // Second visit to the same path (a duplicate entry): keep the first
        // node, but prefer real entry data over the placeholder directory.
        if (entry != nullptr) found->second->entry_data = *entry;
        return found->second;
    }
    
    // Create dummy entry if none provided (for intermediate directories)
    bfr::gui::ManifestEntry dummy;
    dummy.path = full_path;
    dummy.is_directory = is_dir;
    dummy.status = bfr::gui::EntryStatus::Unknown;
    
    const auto& data = entry ? *entry : dummy;
    
    auto new_node = std::make_unique<Node>(path_part, full_path, is_dir, data, parent);
    Node* ptr = new_node.get();
    parent->children.push_back(std::move(new_node));
    parent->children_by_name.emplace(path_part, ptr);
    return ptr;
}

QModelIndex ManifestModel::index(int row, int column, const QModelIndex &parent) const {
    if (!hasIndex(row, column, parent)) return {};

    Node *parentNode = parent.isValid() ? static_cast<Node*>(parent.internalPointer()) : root_node_.get();
    
    if (row < static_cast<int>(parentNode->children.size())) {
        return createIndex(row, column, parentNode->children[row].get());
    }
    return {};
}

QModelIndex ManifestModel::parent(const QModelIndex &child) const {
    if (!child.isValid()) return {};

    Node *childNode = static_cast<Node*>(child.internalPointer());
    Node *parentNode = childNode->parent_node;

    if (parentNode == nullptr || parentNode == root_node_.get()) return {};

    // A valid model index needs the parent's row within its own parent, not 0.
    Node *grandparent = parentNode->parent_node;
    int row = 0;
    if (grandparent != nullptr) {
        const auto& siblings = grandparent->children;
        for (int i = 0; i < static_cast<int>(siblings.size()); ++i) {
            if (siblings[i].get() == parentNode) {
                row = i;
                break;
            }
        }
    }
    return createIndex(row, 0, parentNode);
}

int ManifestModel::rowCount(const QModelIndex &parent) const {
    Node *parentNode = parent.isValid() ? static_cast<Node*>(parent.internalPointer()) : root_node_.get();
    return parentNode->children.size();
}

int ManifestModel::columnCount(const QModelIndex &) const {
    return 4; // Name, Status, Size, Path
}

QVariant ManifestModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid()) return {};

    Node *node = static_cast<Node*>(index.internalPointer());
    const auto& entry = node->entry_data;

    switch (role) {
        case Qt::DisplayRole:
            switch (index.column()) {
                case 0: return QString::fromStdString(node->name);
                case 1: return QString::fromLatin1(bfr::gui::to_string(entry.status));
                case 2: 
                    if (!entry.is_directory) {
                        return QLocale().formattedDataSize(static_cast<qint64>(entry.size));
                    }
                    return "";
                case 3: return QString::fromStdString(entry.path);
            }
            break;
        
        case Qt::ForegroundRole:
            if (index.column() == 1) {
                return QBrush(getColorForStatus(entry.status));
            }
            break;
    }
    return {};
}

QVariant ManifestModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation == Qt::Horizontal && role == Qt::DisplayRole) {
        switch (section) {
            case 0: return "Name";
            case 1: return "Status";
            case 2: return "Size";
            case 3: return "Path";
        }
    }
    return {};
}

const bfr::gui::ManifestEntry* ManifestModel::entryAt(const QModelIndex &index) const {
    if (!index.isValid()) return nullptr;
    Node *node = static_cast<Node*>(index.internalPointer());
    return &node->entry_data;
}

QColor ManifestModel::getColorForStatus(bfr::gui::EntryStatus status) const {
    using S = bfr::gui::EntryStatus;
    switch (status) {
        case S::Verified: return QColor(theme::toneColor("success"));
        case S::Partial:
        case S::Unverified: return QColor(theme::toneColor("warning"));
        case S::Conflict:
        case S::Corrupted:
        case S::Missing: return QColor(theme::toneColor("error"));
        default: return QColor(QString::fromLatin1(theme::current().text));
    }
}
