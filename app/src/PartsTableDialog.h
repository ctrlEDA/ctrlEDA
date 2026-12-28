#pragma once

#include "ctrleda/core/PartsTable.h"
#include "ctrleda/mcp/Session.h"

#include <QDialog>

class QCheckBox;
class QLabel;
class QLineEdit;
class QTableWidget;

// Every part of the design in one table, as KiCad's Symbol Fields Table: values, footprints and fields are typed into the
// cells, copied and pasted over many of them, found by a filter; parts that are the same can be shown in one row.
class PartsTableDialog : public QDialog {
    Q_OBJECT

public:
    PartsTableDialog(ctrleda::mcp::Session& session, QWidget* parent);
    // What was changed and not yet taken over.
    std::vector<ctrleda::core::PartChange> changes() const;
    bool apply();

signals:
    void partPicked(const QString& reference);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    ctrleda::mcp::Session& m_session;
    std::vector<ctrleda::core::PartRow> m_was, m_now;
    QStringList m_fields;                        // the columns after the fixed ones
    std::vector<std::vector<std::size_t>> m_rows;  // the parts of each row of the table
    QTableWidget* m_table = nullptr;
    QLineEdit* m_filter = nullptr;
    QCheckBox* m_grouped = nullptr;
    QLabel* m_state = nullptr;
    int m_sorted = 0;
    bool m_down = false, m_filling = false;
    void read();
    void fill();
    void cellChanged(int row, int column);
    QString valueOf(const ctrleda::core::PartRow& part, int column) const;
    void setValue(ctrleda::core::PartRow& part, int column, const QString& text);
    void addField();
    void renameField();
    void removeField();
    void copyCells();
    void pasteCells();
    void clearCells();
    void exportCsv();
};
