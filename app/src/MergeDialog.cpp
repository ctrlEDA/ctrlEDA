#include "MergeDialog.h"

#include "Findings.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

using namespace ctrleda;

MergeDialog::MergeDialog(const std::string& base, const std::string& ours, const std::string& theirs, const QString& other, QWidget* parent)
    : QDialog(parent), m_base(base), m_ours(ours), m_theirs(theirs), m_first(io::mergeBoards(base, ours, theirs)) {
    setObjectName(QStringLiteral("merge"));
    setWindowTitle(tr("Merge the Board with %1").arg(other));
    resize(820, 420);
    auto* layout = new QVBoxLayout(this);
    QString told = tr("Changes taken over from the other version: %1.").arg(m_first.fromTheirs);
    for (const std::string& name : m_first.renamed) told += QLatin1Char('\n') + tr("Both versions added a part of the same name; the other one is called anew: %1").arg(QString::fromStdString(name));
    told += QLatin1Char('\n') + (m_first.conflicts.empty() ? tr("Nothing was changed differently on both sides.") : tr("Changed differently on both sides: %1. Choose what to take.").arg(m_first.conflicts.size()));
    auto* note = new QLabel(told, this);
    note->setObjectName(QStringLiteral("told"));
    note->setWordWrap(true);
    layout->addWidget(note);
    m_table = new QTableWidget(static_cast<int>(m_first.conflicts.size()), 5, this);
    m_table->setObjectName(QStringLiteral("conflicts"));
    m_table->setHorizontalHeaderLabels({tr("What"), tr("Before"), tr("This version"), tr("The other version"), tr("Take")});
    m_table->verticalHeader()->hide();
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const io::MergeConflict& conflict = m_first.conflicts[static_cast<std::size_t>(row)];
        const auto shown = [](const std::string& value) { return value == "(removed)" ? tr("(removed)") : value == "(not there)" ? tr("(not there)") : QString::fromStdString(value); };
        const QString cells[] = {findings::inLanguage(conflict.what), shown(conflict.base), shown(conflict.ours), shown(conflict.theirs)};
        for (int column = 0; column < 4; ++column) {
            auto* item = new QTableWidgetItem(cells[column]);
            item->setToolTip(cells[column]);
            m_table->setItem(row, column, item);
        }
        auto* take = new QComboBox(m_table);
        take->addItems({tr("This version"), tr("The other version")});
        take->setCurrentIndex(conflict.tookTheirs ? 1 : 0);
        m_table->setCellWidget(row, 4, take);
    }
    m_table->resizeColumnsToContents();
    for (int column = 0; column < 4; ++column) m_table->setColumnWidth(column, std::min(m_table->columnWidth(column), 230));
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setVisible(m_table->rowCount() > 0);
    layout->addWidget(m_table, 1);
    if (m_table->rowCount() == 0) layout->addStretch(1);
    auto* row = new QHBoxLayout;
    for (int side = 0; side < 2; ++side) {
        auto* all = new QPushButton(side == 0 ? tr("All from This Version") : tr("All from the Other Version"), this);
        all->setObjectName(side == 0 ? QStringLiteral("allOurs") : QStringLiteral("allTheirs"));
        all->setAutoDefault(false);
        all->setVisible(m_table->rowCount() > 0);
        connect(all, &QPushButton::clicked, this, [this, side] {
            for (int i = 0; i < m_table->rowCount(); ++i) static_cast<QComboBox*>(m_table->cellWidget(i, 4))->setCurrentIndex(side);
        });
        row->addWidget(all);
    }
    row->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Merge"));
    row->addWidget(buttons);
    layout->addLayout(row);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

io::MergeResult MergeDialog::result() const {
    std::map<std::string, bool> choices;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        choices[m_first.conflicts[static_cast<std::size_t>(row)].path] = static_cast<const QComboBox*>(m_table->cellWidget(row, 4))->currentIndex() == 1;
    }
    return choices.empty() ? m_first : io::mergeBoards(m_base, m_ours, m_theirs, choices);
}
