#pragma once

#include "ctrleda/io/Merge.h"

#include <QDialog>

class QLabel;
class QTableWidget;

// Two versions of the board put together: what both sides changed differently stands in a table, and for each such place
// one chooses which of the two is taken.
class MergeDialog : public QDialog {
    Q_OBJECT

public:
    // Throws std::runtime_error when one of the texts is no board.
    MergeDialog(const std::string& base, const std::string& ours, const std::string& theirs, const QString& other, QWidget* parent);
    // The merged board, as the choices are now.
    ctrleda::io::MergeResult result() const;

private:
    std::string m_base, m_ours, m_theirs;
    ctrleda::io::MergeResult m_first;
    QTableWidget* m_table = nullptr;
};
