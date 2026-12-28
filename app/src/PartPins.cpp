#include "PartPins.h"

#include "Findings.h"

#include "ctrleda/core/PartsTable.h"
#include "ctrleda/core/PinSwap.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/io/KicadImport.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <set>
#include <stdexcept>

using namespace ctrleda::core;

namespace {

QString tr(const char* text) { return QCoreApplication::translate("PartPins", text); }

const SchSymbol* unitOf(const Schematic& sheet, const std::string& reference) {
    for (const SchSymbol& symbol : sheet.symbols) if (symbol.reference == reference) return &symbol;
    for (const Schematic& child : sheet.children) if (const SchSymbol* found = unitOf(child, reference)) return found;
    return nullptr;
}

}  // namespace

void editPartPins(QWidget* parent, ctrleda::mcp::Session& session, const QString& wanted) {
    Board& board = session.board;
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("partPins"));
    dialog.setWindowTitle(tr("Pins, Pads and Swapping"));
    dialog.resize(620, 560);
    auto* layout = new QVBoxLayout(&dialog);
    auto* part = new QComboBox(&dialog);
    part->setObjectName(QStringLiteral("part"));
    for (const PartRow& row : partRows(board)) {
        if (!row.onBoardOnly) part->addItem(QString::fromStdString(row.reference) + QStringLiteral("  ") + QString::fromStdString(row.value), QString::fromStdString(row.reference));
    }
    if (part->count() == 0) return;
    part->setCurrentIndex(std::max(0, part->findData(wanted)));
    layout->addWidget(part);
    auto* table = new QTableWidget(0, 5, &dialog);
    table->setObjectName(QStringLiteral("pins"));
    table->setHorizontalHeaderLabels({tr("Pin"), tr("Name"), tr("Unit"), tr("Net"), tr("Pads")});
    table->verticalHeader()->hide();
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(table, 1);
    auto* note = new QLabel(tr("Select two pins that do the same to swap them. The pads of a pin are typed into the last column, several with a comma between; empty: the pad with the number of the pin, -: none."), &dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* state = new QLabel(&dialog);
    state->setObjectName(QStringLiteral("state"));
    state->setWordWrap(true);
    auto* row = new QHBoxLayout;
    auto* swap = new QPushButton(tr("Swap the Two Pins"), &dialog);
    swap->setObjectName(QStringLiteral("swapPins"));
    swap->setAutoDefault(false);
    row->addWidget(swap);
    row->addStretch(1);
    auto* first = new QComboBox(&dialog);
    auto* second = new QComboBox(&dialog);
    first->setObjectName(QStringLiteral("firstUnit"));
    second->setObjectName(QStringLiteral("secondUnit"));
    auto* swapUnits = new QPushButton(tr("Swap the Units"), &dialog);
    swapUnits->setObjectName(QStringLiteral("swapUnits"));
    swapUnits->setAutoDefault(false);
    row->addWidget(first), row->addWidget(second), row->addWidget(swapUnits);
    layout->addLayout(row);
    layout->addWidget(state);
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QObject::connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(close);

    bool filling = false;
    const auto reference = [&] { return part->currentData().toString().toStdString(); };
    const auto fill = [&] {
        filling = true;
        const std::vector<SwapPin> pins = swapPins(board.schematic, reference());
        const SchSymbol* symbol = unitOf(board.schematic, reference());
        table->setRowCount(static_cast<int>(pins.size()));
        std::set<int> units;
        for (int i = 0; i < table->rowCount(); ++i) {
            const SwapPin& pin = pins[static_cast<std::size_t>(i)];
            QStringList pads;
            if (symbol) for (const std::string& pad : padsOfPin(*symbol, pin.number)) pads << QString::fromStdString(pad);
            const QString cells[] = {QString::fromStdString(pin.number), QString::fromStdString(pin.name), pin.unit > 0 ? QString::number(pin.unit) : tr("all"),
                                     QString::fromStdString(pin.net), pads.isEmpty() ? QStringLiteral("-") : pads.join(QLatin1Char(','))};
            for (int column = 0; column < 5; ++column) {
                auto* item = new QTableWidgetItem(cells[column]);
                if (column < 4) item->setFlags(item->flags() & ~Qt::ItemIsEditable);
                table->setItem(i, column, item);
            }
            if (pin.unit > 0) units.insert(pin.unit);
        }
        for (QComboBox* box : {first, second}) {
            const int keep = box->currentData().toInt();
            box->clear();
            for (int unit : units) box->addItem(tr("Unit %1").arg(QChar('A' + (unit - 1) % 26)), unit);
            box->setCurrentIndex(std::max(0, box->findData(keep)));
        }
        if (second->currentIndex() == first->currentIndex() && second->count() > 1) second->setCurrentIndex(first->currentIndex() == 0 ? 1 : 0);
        for (QWidget* widget : std::initializer_list<QWidget*>{first, second, swapUnits}) widget->setVisible(units.size() > 1);
        table->resizeColumnsToContents();
        table->horizontalHeader()->setStretchLastSection(true);
        filling = false;
    };
    const auto act = [&](const auto& change, const QString& done) {
        session.checkpoint();
        try {
            change();
        } catch (const std::exception& error) {
            session.takeBack();
            state->setText(findings::inLanguage(error.what()));
            fill();
            return;
        }
        if (!board.zones.empty()) fillZones(board);
        session.notify();
        state->setText(done);
        fill();
    };
    QObject::connect(part, &QComboBox::currentIndexChanged, &dialog, [&] { state->clear(); fill(); });
    QObject::connect(swap, &QPushButton::clicked, &dialog, [&] {
        const QModelIndexList rows = table->selectionModel()->selectedRows();
        if (rows.size() != 2) {
            state->setText(tr("Select two pins in the table."));
            return;
        }
        const QString a = table->item(rows[0].row(), 0)->text(), b = table->item(rows[1].row(), 0)->text();
        act([&] { swapPinsOf(board, reference(), a.toStdString(), b.toStdString()); }, tr("Pins %1 and %2 changed places. Tracks stay as they are; the check of the board tells which lead to the wrong pad.").arg(a, b));
    });
    QObject::connect(swapUnits, &QPushButton::clicked, &dialog, [&] {
        act([&] { swapUnitsOf(board, reference(), first->currentData().toInt(), second->currentData().toInt()); }, tr("The units changed places."));
    });
    QObject::connect(table, &QTableWidget::cellChanged, &dialog, [&](int changed, int column) {
        if (filling || column != 4) return;
        std::map<std::string, std::string> map;
        for (int i = 0; i < table->rowCount(); ++i) {
            const std::string number = table->item(i, 0)->text().toStdString();
            const std::string pads = table->item(i, 4)->text().remove(QLatin1Char(' ')).toStdString();
            std::string usual;
            for (const std::string& pad : expandPinNumber(number)) usual += (usual.empty() ? "" : ",") + pad;
            if (!pads.empty() && pads != usual) map[number] = pads;
        }
        (void)changed;
        act([&] {
            PartChange change;
            change.reference = reference();
            change.fields[kPinMapField] = writePinMap(map);
            changeParts(board, {change});
            // The pads of this part take the nets the schematic gives them now.
            const int index = board.findFootprint(reference());
            if (index < 0) return;
            for (Pad& pad : board.footprints[static_cast<std::size_t>(index)].pads) pad.net = 0;
            for (const ctrleda::io::NetlistNet& net : ctrleda::io::schematicNetlist(board.schematic).nets) {
                for (const auto& [one, name] : net.pins) {
                    if (one != reference()) continue;
                    const int number = board.addNet(net.name);
                    for (Pad& pad : board.footprints[static_cast<std::size_t>(index)].pads) if (pad.name == name) pad.net = number;
                }
            }
        }, tr("The pins go to these pads now."));
    });
    fill();
    dialog.exec();
}
