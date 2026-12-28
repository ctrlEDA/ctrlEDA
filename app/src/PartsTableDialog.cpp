#include "PartsTableDialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <set>

using namespace ctrleda::core;

namespace {
enum Column { References, Quantity, Value, FootprintName, DoNotPlace, FirstField };
QString text(const std::string& value) { return QString::fromStdString(value); }
}  // namespace

PartsTableDialog::PartsTableDialog(ctrleda::mcp::Session& session, QWidget* parent) : QDialog(parent), m_session(session) {
    setObjectName(QStringLiteral("partsTable"));
    setWindowTitle(tr("Table of All Parts"));
    setWindowFlag(Qt::WindowMaximizeButtonHint);
    resize(1000, 600);
    auto* layout = new QVBoxLayout(this);
    auto* top = new QHBoxLayout;
    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("filter"));
    m_filter->setPlaceholderText(tr("Show only rows with these words"));
    m_filter->setClearButtonEnabled(true);
    m_grouped = new QCheckBox(tr("Same parts in one row"), this);
    m_grouped->setObjectName(QStringLiteral("grouped"));
    m_grouped->setChecked(true);
    top->addWidget(m_filter, 1);
    top->addWidget(m_grouped);
    layout->addLayout(top);
    m_table = new QTableWidget(this);
    m_table->setObjectName(QStringLiteral("parts"));
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setSectionsClickable(true);
    m_table->horizontalHeader()->setSectionsMovable(true);
    m_table->horizontalHeader()->setSortIndicatorShown(true);
    m_table->installEventFilter(this);
    layout->addWidget(m_table, 1);
    m_state = new QLabel(this);
    m_state->setObjectName(QStringLiteral("state"));
    m_state->setWordWrap(true);
    layout->addWidget(m_state);
    auto* row = new QHBoxLayout;
    const auto button = [&](const QString& title, const char* name, void (PartsTableDialog::*act)()) {
        auto* made = new QPushButton(title, this);
        made->setObjectName(QLatin1String(name));
        made->setAutoDefault(false);
        connect(made, &QPushButton::clicked, this, act);
        row->addWidget(made);
    };
    button(tr("Add a Field..."), "addField", &PartsTableDialog::addField);
    button(tr("Rename the Field..."), "renameField", &PartsTableDialog::renameField);
    button(tr("Remove the Field"), "removeField", &PartsTableDialog::removeField);
    button(tr("Export CSV..."), "exportCsv", &PartsTableDialog::exportCsv);
    row->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
    row->addWidget(buttons);
    layout->addLayout(row);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] { apply(); accept(); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this] { apply(); });
    connect(m_filter, &QLineEdit::textChanged, this, &PartsTableDialog::fill);
    connect(m_grouped, &QCheckBox::toggled, this, &PartsTableDialog::fill);
    connect(m_table, &QTableWidget::cellChanged, this, &PartsTableDialog::cellChanged);
    connect(m_table, &QTableWidget::currentCellChanged, this, [this](int now, int, int, int) {
        if (!m_filling && now >= 0 && now < static_cast<int>(m_rows.size())) emit partPicked(text(m_now[m_rows[static_cast<std::size_t>(now)].front()].reference));
    });
    connect(m_table->horizontalHeader(), &QHeaderView::sectionClicked, this, [this](int column) {
        m_down = m_sorted == column && !m_down;
        m_sorted = column;
        fill();
    });
    read();
}

void PartsTableDialog::read() {
    m_was = m_now = partRows(m_session.board);
    // The fields people fill in come first, then the others by name.
    std::set<QString> all;
    for (const PartRow& part : m_now) for (const auto& [name, value] : part.fields) all.insert(text(name));
    QStringList columns{QStringLiteral("manufacturer"), QStringLiteral("mpn"), QStringLiteral("supplier"), QStringLiteral("supplier_pn"), QStringLiteral("datasheet"), QStringLiteral("description")};
    for (const QString& name : m_fields) if (!columns.contains(name)) columns << name;   // added here, still empty
    for (const QString& name : all) if (!columns.contains(name) && !name.startsWith(QLatin1String("ki_"))) columns << name;
    m_fields = columns;
    fill();
}

QString PartsTableDialog::valueOf(const PartRow& part, int column) const {
    if (column == References) return text(part.reference);
    if (column == Value) return text(part.value);
    if (column == FootprintName) return text(part.footprint);
    if (column == DoNotPlace) return part.doNotPlace ? QStringLiteral("1") : QString();
    const int field = column - FirstField;
    if (field < 0 || field >= m_fields.size()) return {};
    const auto found = part.fields.find(m_fields[field].toStdString());
    return found == part.fields.end() ? QString() : text(found->second);
}

void PartsTableDialog::setValue(PartRow& part, int column, const QString& typed) {
    if (column == Value) part.value = typed.toStdString();
    else if (column == FootprintName && !part.onBoardOnly) part.footprint = typed.toStdString();
    else if (column == DoNotPlace) part.doNotPlace = !typed.isEmpty() && typed != QLatin1String("0");
    else if (column >= FirstField && column - FirstField < m_fields.size()) {
        const std::string name = m_fields[column - FirstField].toStdString();
        if (typed.isEmpty()) part.fields.erase(name);
        else part.fields[name] = typed.toStdString();
    }
}

void PartsTableDialog::fill() {
    m_filling = true;
    const QStringList words = m_filter->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    // Parts with the same value, footprint and fields are one row.
    std::map<QStringList, std::size_t> at;
    m_rows.clear();
    for (std::size_t i = 0; i < m_now.size(); ++i) {
        const PartRow& part = m_now[i];
        QStringList key;
        for (int column = Value; column < FirstField + m_fields.size(); ++column) key << valueOf(part, column);
        const QString whole = text(part.reference) + QLatin1Char('\n') + key.join(QLatin1Char('\n'));
        if (!std::all_of(words.begin(), words.end(), [&](const QString& word) { return whole.contains(word, Qt::CaseInsensitive); })) continue;
        if (m_grouped->isChecked()) {
            // A resistor and a capacitor of the same value are not the same part.
            key << text(part.reference).remove(QRegularExpression(QStringLiteral("\\d+$")));
            const auto [there, fresh] = at.emplace(key, m_rows.size());
            if (!fresh) {
                m_rows[there->second].push_back(i);
                continue;
            }
        }
        m_rows.push_back({i});
    }
    if (m_sorted != References) {
        std::stable_sort(m_rows.begin(), m_rows.end(), [&](const auto& a, const auto& b) {
            if (m_sorted == Quantity) return a.size() < b.size();
            return QString::localeAwareCompare(valueOf(m_now[a.front()], m_sorted), valueOf(m_now[b.front()], m_sorted)) < 0;
        });
    }
    if (m_down) std::reverse(m_rows.begin(), m_rows.end());
    m_table->clear();
    m_table->setColumnCount(FirstField + static_cast<int>(m_fields.size()));
    m_table->setRowCount(static_cast<int>(m_rows.size()));
    m_table->setHorizontalHeaderLabels(QStringList{tr("Reference"), tr("Quantity"), tr("Value"), tr("Footprint"), tr("Do not place")} + m_fields);
    m_table->horizontalHeader()->setSortIndicator(m_sorted, m_down ? Qt::DescendingOrder : Qt::AscendingOrder);
    std::map<std::string, const PartRow*> was;
    for (const PartRow& part : m_was) was[part.reference] = &part;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const std::vector<std::size_t>& parts = m_rows[static_cast<std::size_t>(row)];
        std::vector<std::string> references;
        for (std::size_t i : parts) references.push_back(m_now[i].reference);
        for (int column = 0; column < m_table->columnCount(); ++column) {
            auto* item = new QTableWidgetItem;
            if (column == References) item->setText(text(shortReferences(references)));
            else if (column == Quantity) item->setText(QString::number(parts.size()));
            else if (column == DoNotPlace) item->setCheckState(m_now[parts.front()].doNotPlace ? Qt::Checked : Qt::Unchecked);
            else item->setText(valueOf(m_now[parts.front()], column));
            Qt::ItemFlags flags = item->flags();
            if (column == References || column == Quantity || column == DoNotPlace || (column == FootprintName && m_now[parts.front()].onBoardOnly)) flags &= ~Qt::ItemIsEditable;
            item->setFlags(flags);
            // What is changed and not yet taken over is seen.
            if (column >= Value && std::any_of(parts.begin(), parts.end(), [&](std::size_t i) { return valueOf(*was[m_now[i].reference], column) != valueOf(m_now[i], column); })) {
                QFont font = m_table->font();
                font.setBold(true);
                item->setFont(font);
            }
            m_table->setItem(row, column, item);
        }
    }
    m_table->resizeColumnsToContents();
    for (int column = 0; column < m_table->columnCount(); ++column) m_table->setColumnWidth(column, std::min(m_table->columnWidth(column), 260));
    m_filling = false;
    const std::size_t changed = changes().size();
    m_state->setText(tr("Parts: %1, rows: %2, changed: %3").arg(m_now.size()).arg(m_rows.size()).arg(changed));
}

void PartsTableDialog::cellChanged(int row, int column) {
    if (m_filling || row < 0 || row >= static_cast<int>(m_rows.size())) return;
    const QTableWidgetItem* item = m_table->item(row, column);
    const QString typed = column == DoNotPlace ? (item->checkState() == Qt::Checked ? QStringLiteral("1") : QString()) : item->text().trimmed();
    for (std::size_t i : m_rows[static_cast<std::size_t>(row)]) setValue(m_now[i], column, typed);
    // The rows stay where they are while one types; only the state is told anew.
    m_filling = true;
    QFont font = m_table->font();
    font.setBold(true);
    m_table->item(row, column)->setFont(font);
    m_filling = false;
    m_state->setText(tr("Parts: %1, rows: %2, changed: %3").arg(m_now.size()).arg(m_rows.size()).arg(changes().size()));
}

std::vector<PartChange> PartsTableDialog::changes() const {
    std::vector<PartChange> all;
    for (std::size_t i = 0; i < m_now.size(); ++i) {
        const PartRow &was = m_was[i], &now = m_now[i];
        PartChange change;
        change.reference = now.reference;
        if (was.value != now.value) change.value = now.value;
        if (was.footprint != now.footprint) change.footprint = now.footprint;
        if (was.doNotPlace != now.doNotPlace) change.doNotPlace = now.doNotPlace;
        for (const auto& [name, value] : now.fields) if (!was.fields.count(name) || was.fields.at(name) != value) change.fields[name] = value;
        for (const auto& [name, value] : was.fields) if (!now.fields.count(name)) change.fields[name] = "";
        if (!change.empty()) all.push_back(change);
    }
    return all;
}

bool PartsTableDialog::apply() {
    const std::vector<PartChange> all = changes();
    if (all.empty()) return false;
    m_session.checkpoint();
    changeParts(m_session.board, all);
    m_session.notify();
    read();
    return true;
}

void PartsTableDialog::addField() {
    bool fine = false;
    const QString name = QInputDialog::getText(this, tr("Add a Field"), tr("Name of the field"), QLineEdit::Normal, {}, &fine).trimmed();
    if (!fine || name.isEmpty() || m_fields.contains(name)) return;
    m_fields << name;
    fill();
    m_table->setCurrentCell(0, m_table->columnCount() - 1);
}

void PartsTableDialog::renameField() {
    const int field = m_table->currentColumn() - FirstField;
    if (field < 0 || field >= m_fields.size()) {
        m_state->setText(tr("Click into the column of the field first."));
        return;
    }
    const QString old = m_fields[field];
    bool fine = false;
    const QString name = QInputDialog::getText(this, tr("Rename the Field"), tr("Name of the field"), QLineEdit::Normal, old, &fine).trimmed();
    if (!fine || name.isEmpty() || name == old || m_fields.contains(name)) return;
    for (PartRow& part : m_now) {
        const auto found = part.fields.find(old.toStdString());
        if (found == part.fields.end()) continue;
        const std::string value = found->second;
        part.fields.erase(found);
        part.fields[name.toStdString()] = value;
    }
    m_fields[field] = name;
    fill();
}

void PartsTableDialog::removeField() {
    const int field = m_table->currentColumn() - FirstField;
    if (field < 0 || field >= m_fields.size()) {
        m_state->setText(tr("Click into the column of the field first."));
        return;
    }
    for (PartRow& part : m_now) part.fields.erase(m_fields[field].toStdString());
    m_fields.removeAt(field);
    fill();
}

bool PartsTableDialog::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_table && event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->matches(QKeySequence::Copy)) { copyCells(); return true; }
        if (key->matches(QKeySequence::Paste)) { pasteCells(); return true; }
        if (key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace) { clearCells(); return true; }
    }
    return QDialog::eventFilter(watched, event);
}

void PartsTableDialog::copyCells() {
    const QList<QTableWidgetSelectionRange> ranges = m_table->selectedRanges();
    if (ranges.isEmpty()) return;
    QStringList lines;
    for (int row = ranges[0].topRow(); row <= ranges[0].bottomRow(); ++row) {
        QStringList cells;
        for (int column = ranges[0].leftColumn(); column <= ranges[0].rightColumn(); ++column) {
            const QTableWidgetItem* item = m_table->item(row, column);
            cells << (column == DoNotPlace ? (item->checkState() == Qt::Checked ? QStringLiteral("1") : QString()) : item->text());
        }
        lines << cells.join(QLatin1Char('\t'));
    }
    QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
}

// One cell copied goes into every selected cell; a block of cells (from a spreadsheet too) goes in from the first one.
void PartsTableDialog::pasteCells() {
    QString clip = QApplication::clipboard()->text();
    if (clip.endsWith(QLatin1Char('\n'))) clip.chop(1);
    const QStringList lines = clip.split(QLatin1Char('\n'));
    const auto put = [&](int row, int column, const QString& typed) {
        if (row >= m_table->rowCount() || column >= m_table->columnCount()) return;
        for (std::size_t i : m_rows[static_cast<std::size_t>(row)]) setValue(m_now[i], column, typed.trimmed());
    };
    const QList<QTableWidgetItem*> selected = m_table->selectedItems();
    if (selected.isEmpty()) return;
    if (lines.size() == 1 && !clip.contains(QLatin1Char('\t'))) {
        for (const QTableWidgetItem* item : selected) put(item->row(), item->column(), clip);
    } else {
        const int top = m_table->selectedRanges().constFirst().topRow(), left = m_table->selectedRanges().constFirst().leftColumn();
        for (int line = 0; line < lines.size(); ++line) {
            const QStringList cells = lines[line].split(QLatin1Char('\t'));
            for (int cell = 0; cell < cells.size(); ++cell) put(top + line, left + cell, cells[cell]);
        }
    }
    fill();
}

void PartsTableDialog::clearCells() {
    for (const QTableWidgetItem* item : m_table->selectedItems()) {
        for (std::size_t i : m_rows[static_cast<std::size_t>(item->row())]) if (item->column() != FootprintName) setValue(m_now[i], item->column(), {});
    }
    fill();
}

void PartsTableDialog::exportCsv() {
    const QString path = QFileDialog::getSaveFileName(this, tr("Export CSV"), text(m_session.board.name) + QStringLiteral("-parts.csv"), tr("Tables (*.csv)"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("Export CSV"), file.errorString());
        return;
    }
    const auto quoted = [](QString cell) { return QLatin1Char('"') + cell.replace(QLatin1Char('"'), QLatin1String("\"\"")) + QLatin1Char('"'); };
    QStringList head;
    for (int column = 0; column < m_table->columnCount(); ++column) head << quoted(m_table->horizontalHeaderItem(column)->text());
    file.write("\xEF\xBB\xBF");
    file.write(head.join(QLatin1Char(',')).toUtf8() + "\r\n");
    for (int row = 0; row < m_table->rowCount(); ++row) {
        QStringList cells;
        for (int column = 0; column < m_table->columnCount(); ++column) {
            const QTableWidgetItem* item = m_table->item(row, column);
            cells << quoted(column == DoNotPlace ? (item->checkState() == Qt::Checked ? QStringLiteral("1") : QString()) : item->text());
        }
        file.write(cells.join(QLatin1Char(',')).toUtf8() + "\r\n");
    }
}
