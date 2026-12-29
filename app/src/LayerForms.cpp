#include "LayerForms.h"

#include "LengthBox.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <vector>

using namespace ctrleda::core;

namespace {

QString tr(const char* text) { return QCoreApplication::translate("LayerForms", text); }

enum How { AsNear, Own, None };

struct Row {
    int layer = 0;
    QComboBox* how = nullptr;
    QComboBox* shape = nullptr;
    LengthBox *width = nullptr, *height = nullptr;
};

constexpr PadShape kShapes[] = {PadShape::Circle, PadShape::Rect, PadShape::Oval, PadShape::RoundRect, PadShape::Polygon};

// `round`: a via, which has a diameter alone.
bool edit(QWidget* parent, const PadForm& near, std::map<int, PadForm>& forms, int copperLayers, bool round) {
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("layerForms"));
    dialog.setWindowTitle(tr("Copper on Other Layers"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* note = new QLabel(round ? tr("The size on the first layer is the diameter of the via. Here are the layers where it differs.")
                                  : tr("The shape in the table of pads is that of the side the part lies on. Here are the layers where it differs."), &dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    std::vector<int> layers;
    if (copperLayers == 0 || copperLayers > 2 || forms.count(kInnerForms)) layers.push_back(kInnerForms);
    for (int i = 1; i + 1 < copperLayers; ++i) layers.push_back(i);
    for (const auto& [layer, form] : forms) if (layer > 0 && std::find(layers.begin(), layers.end(), layer) == layers.end()) layers.push_back(layer);
    layers.push_back(kFarForm);

    auto* table = new QTableWidget(static_cast<int>(layers.size()), round ? 3 : 5, &dialog);
    table->setObjectName(QStringLiteral("layerFormTable"));
    table->setHorizontalHeaderLabels(round ? QStringList{tr("Layer"), tr("Copper"), tr("Diameter")} : QStringList{tr("Layer"), tr("Copper"), tr("Shape"), tr("Width"), tr("Height")});
    table->verticalHeader()->hide();
    std::vector<Row> rows;
    for (std::size_t i = 0; i < layers.size(); ++i) {
        Row row;
        row.layer = layers[i];
        const auto found = forms.find(row.layer);
        const bool own = found != forms.end();
        const PadForm form = own ? found->second : near;
        const int r = static_cast<int>(i);
        auto* name = new QTableWidgetItem(row.layer == kInnerForms ? tr("all inner layers") : row.layer == kFarForm ? tr("the far side") : tr("inner layer %1").arg(row.layer));
        name->setFlags(Qt::ItemIsEnabled);
        table->setItem(r, 0, name);
        row.how = new QComboBox(table);
        row.how->addItems({row.layer > 0 ? tr("as all inner layers") : tr("as on the near side"), tr("its own"), tr("none")});
        row.how->setCurrentIndex(!own ? AsNear : form.width <= 0 || form.height <= 0 ? None : Own);
        table->setCellWidget(r, 1, row.how);
        const auto length = [&](Coord value) {
            auto* box = new LengthBox(table);
            box->setRange(0.01, 100);
            box->setSingleStep(0.05);
            box->setValue(toMm(value > 0 ? value : near.width));
            return box;
        };
        row.width = length(form.width);
        if (!round) {
            row.shape = new QComboBox(table);
            row.shape->addItems({tr("Circle"), tr("Rectangle"), tr("Oval"), tr("Rounded rectangle")});
            // A polygon is kept as it came; it is drawn in the table of pads, not here.
            if (form.shape == PadShape::Polygon) row.shape->addItem(tr("Polygon"));
            row.shape->setCurrentIndex(static_cast<int>(std::find(std::begin(kShapes), std::end(kShapes), form.shape) - std::begin(kShapes)));
            row.height = length(form.height > 0 ? form.height : near.height);
            table->setCellWidget(r, 2, row.shape);
            table->setCellWidget(r, 3, row.width);
            table->setCellWidget(r, 4, row.height);
        } else {
            table->setCellWidget(r, 2, row.width);
        }
        const auto adjust = [row] {
            const bool own = row.how->currentIndex() == Own, polygon = row.shape && row.shape->currentIndex() == 4;
            row.width->setEnabled(own && !polygon);
            if (row.shape) row.shape->setEnabled(own), row.height->setEnabled(own && !polygon);
        };
        adjust();
        QObject::connect(row.how, &QComboBox::currentIndexChanged, &dialog, adjust);
        if (row.shape) QObject::connect(row.shape, &QComboBox::currentIndexChanged, &dialog, adjust);
        rows.push_back(row);
    }
    table->resizeColumnsToContents();
    table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(table);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(round ? 460 : 620, 320);
    if (dialog.exec() != QDialog::Accepted) return false;

    std::map<int, PadForm> made;
    for (const Row& row : rows) {
        if (row.how->currentIndex() == AsNear) continue;
        const auto found = forms.find(row.layer);
        PadForm form = found == forms.end() ? near : found->second;
        if (row.how->currentIndex() == None) {
            form.width = form.height = 0;
        } else if (!row.shape || kShapes[row.shape->currentIndex()] != PadShape::Polygon) {
            form.shape = row.shape ? kShapes[row.shape->currentIndex()] : PadShape::Circle;
            form.outline.clear();
            form.width = fromMm(row.width->value()), form.height = row.height ? fromMm(row.height->value()) : form.width;
        }
        made[row.layer] = std::move(form);
    }
    if (made == forms) return false;
    forms = std::move(made);
    return true;
}

}  // namespace

bool editLayerForms(QWidget* parent, Pad& pad, int copperLayers) { return edit(parent, formOf(pad), pad.forms, copperLayers, false); }

bool editLayerForms(QWidget* parent, Via& via, int copperLayers) {
    const auto of = [](Coord size) { return PadForm{PadShape::Circle, size, size, 0.25, {}}; };
    std::map<int, PadForm> forms;
    for (const auto& [layer, size] : via.sizes) forms[layer] = of(size);
    if (!edit(parent, of(via.diameter), forms, copperLayers, true)) return false;
    via.sizes.clear();
    for (const auto& [layer, form] : forms) via.sizes[layer] = form.width;
    return true;
}
