#include "Stitchings.h"

#include "LengthBox.h"

#include "ctrleda/core/Stitch.h"
#include "ctrleda/core/Zones.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QCoreApplication>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <set>

using namespace ctrleda::core;

namespace {

QString tr(const char* text) { return QCoreApplication::translate("Stitchings", text); }

// The settings of one stitching; false when the window was closed.
bool ask(QWidget* parent, const Board& board, Board::Stitching& how, const std::vector<Point>& chosen) {
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("stitching"));
    dialog.setWindowTitle(tr("Stitching"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto* name = new QLineEdit(QString::fromStdString(how.name), &dialog);
    name->setObjectName(QStringLiteral("name"));
    auto* net = new QComboBox(&dialog);
    net->setObjectName(QStringLiteral("net"));
    for (std::size_t i = 1; i < board.nets.size(); ++i) net->addItem(QString::fromStdString(board.nets[i].name));
    net->setCurrentText(QString::fromStdString(how.net));
    auto* where = new QComboBox(&dialog);
    where->setObjectName(QStringLiteral("where"));
    where->addItems({tr("All over the board"), tr("In the outline of a pour of the net"), tr("Beside the tracks of other nets (a guard)")});
    where->setCurrentIndex(!how.guarded.empty() ? 2 : how.area.size() >= 3 ? 1 : 0);
    auto* guarded = new QLineEdit(&dialog);
    guarded->setObjectName(QStringLiteral("guarded"));
    QStringList nets;
    for (const std::string& one : how.guarded) nets << QString::fromStdString(one);
    guarded->setText(nets.join(QStringLiteral(", ")));
    guarded->setPlaceholderText(QStringLiteral("CLK*, USB_D+, USB_D-"));
    auto* pattern = new QComboBox(&dialog);
    pattern->setObjectName(QStringLiteral("pattern"));
    pattern->addItems({tr("Grid"), tr("Rows shifted by half"), tr("At random, none nearer than the pitch")});
    pattern->setCurrentIndex(static_cast<int>(how.pattern));
    const auto length = [&](const char* id, Coord value, double least, const QString& none = {}) {
        auto* box = new LengthBox(&dialog);
        box->setObjectName(QLatin1String(id));
        box->setRange(least, 100);
        box->setSingleStep(0.05);
        if (!none.isEmpty()) box->setSpecialValueText(none);
        box->setValue(toMm(value));
        return box;
    };
    auto* pitch = length("pitch", how.pitch, 0.3);
    pitch->setSingleStep(0.5);
    auto* diameter = length("diameter", how.diameter, 0, tr("as the vias of the net"));
    auto* drill = length("drill", how.drill, 0, tr("as the vias of the net"));
    auto* gap = length("gap", how.gap, 0, tr("the clearance"));
    form->addRow(tr("Name"), name);
    form->addRow(tr("Net of the vias"), net);
    form->addRow(tr("Where"), where);
    form->addRow(tr("Nets to guard"), guarded);
    form->addRow(tr("Gap to the track"), gap);
    form->addRow(tr("Pattern"), pattern);
    form->addRow(tr("Way between two vias"), pitch);
    form->addRow(tr("Diameter"), diameter);
    form->addRow(tr("Drill"), drill);
    const auto adjust = [=] {
        guarded->setEnabled(where->currentIndex() == 2);
        gap->setEnabled(where->currentIndex() == 2);
        pattern->setEnabled(where->currentIndex() != 2);
    };
    adjust();
    QObject::connect(where, &QComboBox::currentIndexChanged, &dialog, adjust);
    auto* note = new QLabel(tr("A via stands only where the net is poured on two layers and every clearance is kept."), &dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return false;
    how.name = name->text().trimmed().isEmpty() ? net->currentText().toStdString() : name->text().trimmed().toStdString();
    how.net = net->currentText().toStdString();
    how.pattern = static_cast<Board::Stitching::Pattern>(pattern->currentIndex());
    how.pitch = fromMm(pitch->value());
    how.diameter = fromMm(diameter->value());
    how.drill = fromMm(drill->value());
    if (how.diameter > 0 && how.drill >= how.diameter) how.drill = how.diameter / 2;
    how.gap = fromMm(gap->value());
    how.guarded.clear();
    if (where->currentIndex() == 2) {
        for (const QString& one : guarded->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            if (!one.trimmed().isEmpty()) how.guarded.push_back(one.trimmed().toStdString());
        }
    }
    if (where->currentIndex() != 1) how.area.clear();
    else if (how.area.size() < 3) {
        how.area = chosen;
        const int index = board.findNet(how.net);
        for (const Zone& zone : board.zones) {
            if (how.area.size() < 3 && zone.net == index && zone.outline.size() >= 3) how.area = zone.outline;
        }
    }
    return true;
}

}  // namespace

void editInnerPads(QWidget* parent, ctrleda::mcp::Session& session) {
    Board& board = session.board;
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("innerPads"));
    dialog.setWindowTitle(tr("Unused Pads on Inner Layers"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* why = new QLabel(tr("On inner layers a via or a pad with a plated hole needs copper only where a track or a pour of its net comes to it. Without the rest there is more room for tracks and pours. The outer layers keep their pads."), &dialog);
    why->setWordWrap(true);
    layout->addWidget(why);
    auto* vias = new QCheckBox(tr("Vias"), &dialog);
    vias->setObjectName(QStringLiteral("innerVias"));
    auto* pads = new QCheckBox(tr("Pads with a plated hole"), &dialog);
    pads->setObjectName(QStringLiteral("innerPadsOfParts"));
    vias->setChecked(true), pads->setChecked(true);
    layout->addWidget(vias);
    layout->addWidget(pads);
    auto* state = new QLabel(&dialog);
    state->setObjectName(QStringLiteral("innerState"));
    state->setWordWrap(true);
    if (board.copperLayers <= 2) state->setText(tr("This board has no inner layers."));
    layout->addWidget(state);
    auto* box = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    const auto act = [&](bool on) {
        Board changed = board;
        const int count = setInnerWhereUsed(changed, pads->isChecked(), vias->isChecked(), on);
        if (count > 0) {
            session.checkpoint();
            board = std::move(changed);
            fillZones(board);
            session.notify();
        }
        state->setText(tr("Changed: %1").arg(count));
    };
    for (const bool on : {true, false}) {
        auto* button = box->addButton(on ? tr("Take Off") : tr("Put Back"), QDialogButtonBox::ActionRole);
        button->setObjectName(on ? QStringLiteral("innerOff") : QStringLiteral("innerBack"));
        button->setEnabled(board.copperLayers > 2);
        QObject::connect(button, &QPushButton::clicked, &dialog, [act, on] { act(on); });
    }
    QObject::connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(box);
    dialog.exec();
}

void editStitchings(QWidget* parent, ctrleda::mcp::Session& session) {
    Board& board = session.board;
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("stitchings"));
    dialog.setWindowTitle(tr("Stitching and Guard Vias"));
    dialog.resize(640, 340);
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QTableWidget(0, 5, &dialog);
    list->setObjectName(QStringLiteral("stitchingList"));
    list->setHorizontalHeaderLabels({tr("Name"), tr("Net"), tr("Where"), tr("Pitch"), tr("Vias")});
    list->horizontalHeader()->setStretchLastSection(true);
    list->verticalHeader()->hide();
    list->setSelectionBehavior(QAbstractItemView::SelectRows);
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(list, 1);
    auto* state = new QLabel(&dialog);
    state->setObjectName(QStringLiteral("stitchingState"));
    state->setWordWrap(true);
    layout->addWidget(state);
    const auto fill = [&] {
        const int keep = list->currentRow();
        list->setRowCount(static_cast<int>(board.stitchings.size()));
        for (int row = 0; row < list->rowCount(); ++row) {
            const Board::Stitching& how = board.stitchings[static_cast<std::size_t>(row)];
            const auto vias = std::count_if(board.vias.begin(), board.vias.end(), [&](const Via& via) { return via.stitching == how.name; });
            QStringList nets;
            for (const std::string& one : how.guarded) nets << QString::fromStdString(one);
            const QString cells[] = {QString::fromStdString(how.name), QString::fromStdString(how.net),
                                     !nets.isEmpty() ? tr("beside %1").arg(nets.join(QStringLiteral(", "))) : how.area.size() >= 3 ? tr("in an area") : tr("the whole board"),
                                     LengthBox::tableText(toMm(how.pitch)) + QLatin1Char(' ') + LengthBox::units(), QString::number(vias)};
            for (int column = 0; column < 5; ++column) list->setItem(row, column, new QTableWidgetItem(cells[column]));
        }
        list->resizeColumnsToContents();
        list->horizontalHeader()->setStretchLastSection(true);
        if (list->rowCount() > 0) list->selectRow(std::clamp(keep, 0, list->rowCount() - 1));
    };
    const auto lay = [&](std::size_t at, const std::string& before) {
        if (before != board.stitchings[at].name) removeStitching(board, before);
        fillZones(board);
        const int laid = stitch(board, board.stitchings[at]);
        fillZones(board);
        std::set<int> layers;
        for (const Zone& zone : board.zones) if (zone.net == board.findNet(board.stitchings[at].net) && !zone.filled.empty()) layers.insert(zone.layer);
        state->setText(laid > 0 ? tr("Vias laid: %1").arg(laid)
                                : layers.size() < 2 ? tr("No via laid: %1 is not poured on two copper layers yet.").arg(QString::fromStdString(board.stitchings[at].net))
                                                    : tr("No via laid: there is no room that keeps the clearances."));
        session.notify();
        fill();
    };
    auto* buttons = new QHBoxLayout;
    const auto button = [&](const QString& title, const char* id, const auto& act) {
        auto* made = new QPushButton(title, &dialog);
        made->setObjectName(QLatin1String(id));
        QObject::connect(made, &QPushButton::clicked, &dialog, act);
        buttons->addWidget(made);
        return made;
    };
    const auto freeName = [&](std::string name, std::size_t self) {
        const auto taken = [&](const std::string& one) {
            for (std::size_t i = 0; i < board.stitchings.size(); ++i) if (i != self && board.stitchings[i].name == one) return true;
            return false;
        };
        const std::string stem = name;
        for (int n = 2; taken(name); ++n) name = stem + " " + std::to_string(n);
        return name;
    };
    button(tr("New..."), "stitchingNew", [&] {
        if (board.nets.size() < 2) return;
        Board::Stitching how;
        how.net = board.findNet("GND") > 0 ? "GND" : board.nets[1].name;
        if (!ask(&dialog, board, how, {})) return;
        how.name = freeName(how.name, board.stitchings.size());
        session.checkpoint();
        board.stitchings.push_back(how);
        list->setCurrentCell(-1, -1);
        lay(board.stitchings.size() - 1, how.name);
        list->selectRow(list->rowCount() - 1);
    });
    auto* change = button(tr("Change..."), "stitchingChange", [&] {
        const int row = list->currentRow();
        if (row < 0) return;
        Board::Stitching how = board.stitchings[static_cast<std::size_t>(row)];
        const std::string before = how.name;
        if (!ask(&dialog, board, how, {})) return;
        how.name = freeName(how.name, static_cast<std::size_t>(row));
        session.checkpoint();
        board.stitchings[static_cast<std::size_t>(row)] = how;
        lay(static_cast<std::size_t>(row), before);
    });
    button(tr("Remove"), "stitchingRemove", [&] {
        const int row = list->currentRow();
        if (row < 0) return;
        session.checkpoint();
        removeStitching(board, board.stitchings[static_cast<std::size_t>(row)].name);
        board.stitchings.erase(board.stitchings.begin() + row);
        fillZones(board);
        session.notify();
        state->clear();
        fill();
    });
    button(tr("Lay All Anew"), "stitchingAgain", [&] {
        if (board.stitchings.empty()) return;
        session.checkpoint();
        fillZones(board);
        state->setText(tr("Vias laid: %1").arg(stitchAll(board)));
        fillZones(board);
        session.notify();
        fill();
    });
    buttons->addStretch(1);
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QObject::connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    buttons->addWidget(close);
    layout->addLayout(buttons);
    QObject::connect(list, &QTableWidget::cellDoubleClicked, &dialog, [change] { change->click(); });
    fill();
    dialog.exec();
}
