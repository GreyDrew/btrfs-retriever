#pragma once

#include <QDialog>
#include <QString>

#include <bfr/gui_api.hpp>

class QComboBox;
class QLabel;
class QLineEdit;
class QSortFilterProxyModel;
class QStandardItemModel;
class QTableView;

// Every recovered candidate in a sortable, filterable table.
class RecoveryResultsDialog : public QDialog {
    Q_OBJECT
public:
    RecoveryResultsDialog(const bfr::gui::RecoverySummary &summary, const QString &runDirectory,
                          QWidget *parent = nullptr);

private:
    void buildModel();
    void applyFilters();
    void exportCsv();
    void showContextMenu(const QPoint &pos);
    QString savedPathFor(int sourceRow) const;
    QString selectedPath() const;

    bfr::gui::RecoverySummary summary_;
    QString run_dir_;
    QStandardItemModel *model_ = nullptr;
    QSortFilterProxyModel *proxy_ = nullptr;
    QTableView *table_ = nullptr;
    QLineEdit *text_filter_ = nullptr;
    QComboBox *tier_filter_ = nullptr;
    QComboBox *kind_filter_ = nullptr;
    QLabel *count_label_ = nullptr;
};
