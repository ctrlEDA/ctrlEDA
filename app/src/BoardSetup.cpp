#include "BoardSetup.h"
#include "LengthBox.h"

#include <algorithm>
#include <tuple>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QScrollArea>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include "ctrleda/core/Length.h"
#include "ctrleda/core/SchCheck.h"
#include "ctrleda/drc/Drc.h"
#include "RulesPage.h"
#include <QSpinBox>

using namespace ctrleda::core;

namespace {

// A length of a net class in a cell: empty or 0 means "as the board rules".
QString cellLength(Coord value) { return value > 0 ? QString::number(toMm(value), 'g', 6) : QString(); }

Coord lengthIn(const QTableWidget* table, int row, int column) {
    const QTableWidgetItem* item = table->item(row, column);
    bool ok = false;
    const double mm = item ? item->text().trimmed().replace(',', '.').toDouble(&ok) : 0;
    return ok && mm > 0 ? fromMm(mm) : 0;
}

}  // namespace

BoardSetup::BoardSetup(const Board& board, QWidget* parent)
    : QDialog(parent), m_before(board.rules), m_stackBefore(board.stackup), m_copperLayers(board.copperLayers), m_thickness(board.thickness) {
    setWindowTitle(tr("Board Setup"));
    resize(1020, 700);   // MainWindow keeps it on a smaller screen
    const Rules& rules = board.rules;
    auto* outer = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);
    outer->addWidget(tabs, 1);
    // Every page scrolls, so the window fits a small screen however much a page holds.
    const auto scrolled = [tabs](QWidget* page) {
        auto* scroll = new QScrollArea(tabs);
        scroll->setWidget(page);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        return scroll;
    };

    // ---- rules ------------------------------------------------------------------
    auto* rulesPage = new QWidget(tabs);
    // Two columns: what is drawn and its clearances, and what the manufacturer makes.
    auto* rulesRow = new QHBoxLayout(rulesPage);
    auto* rulesLeft = new QVBoxLayout;
    auto* rulesRight = new QVBoxLayout;
    rulesRow->addLayout(rulesLeft, 1);
    rulesRow->addLayout(rulesRight, 1);
    const auto group = [&](const QString& title) {
        auto* box = new QGroupBox(title, rulesPage);
        (rulesLeft->count() < 2 ? rulesLeft : rulesRight)->addWidget(box);
        return new QFormLayout(box);
    };
    const auto row = [&](QFormLayout* form, const QString& label, const char* name, Coord value, double low) {
        auto* box = new LengthBox(rulesPage);  // shown in the units of View -> Units, read in millimetres
        box->setObjectName(QString::fromLatin1(name));
        box->setRange(low, 20);
        box->setSingleStep(0.05);
        box->setValue(toMm(value));
        form->addRow(label, box);
    };
    QFormLayout* drawing = group(tr("New copper"));
    row(drawing, tr("Track width"), "track_width", rules.trackWidth, 0.05);
    row(drawing, tr("Via diameter"), "via_diameter", rules.viaDiameter, 0.2);
    row(drawing, tr("Via drill"), "via_drill", rules.viaDrill, 0.1);
    row(drawing, tr("Micro via diameter (between neighbouring layers; 0 = none)"), "micro_via_diameter", rules.microViaDiameter, 0);
    row(drawing, tr("Micro via drill"), "micro_via_drill", rules.microViaDrill, 0);
    row(drawing, tr("Narrowed track at tight pads: width (0 = narrowest track)"), "neck_width", rules.neckWidth, 0);
    row(drawing, tr("Narrowed track at tight pads: length at most (0 = 3 mm)"), "neck_length", rules.neckLength, 0);
    QFormLayout* gaps = group(tr("Clearances"));
    row(gaps, tr("Copper to copper"), "clearance", rules.clearance, 0.05);
    row(gaps, tr("Copper to board edge"), "edge_clearance", rules.edgeClearance, 0);
    row(gaps, tr("Copper to hole without copper"), "hole_clearance", rules.holeClearance, 0);
    row(gaps, tr("Silkscreen to pad"), "silk_clearance", rules.silkClearance, 0);
    row(gaps, tr("Between parts (courtyards)"), "courtyard_clearance", rules.courtyardClearance, 0);
    row(gaps, tr("Differential pair: difference in length"), "diff_pair_skew", rules.diffPairSkew, 0);
    row(gaps, tr("Differential pair: gap between its tracks (0 = not checked)"), "diff_pair_gap", rules.diffPairGap, 0);
    row(gaps, tr("New differential pair: width of its tracks (0 = as the net)"), "pair_width", rules.pairWidth, 0);
    row(gaps, tr("New differential pair: gap between them (0 = the clearance)"), "pair_gap", rules.pairGap, 0);
    row(gaps, tr("Differential pair: length run apart (0 = not checked)"), "diff_pair_uncoupled", rules.diffPairUncoupled, 0);
    QFormLayout* maker = group(tr("What the manufacturer makes"));
    row(maker, tr("Narrowest track"), "min_track_width", rules.minTrackWidth, 0.05);
    row(maker, tr("Smallest via"), "min_via_diameter", rules.minViaDiameter, 0.1);
    row(maker, tr("Smallest via drill"), "min_via_drill", rules.minViaDrill, 0.05);
    row(maker, tr("Smallest pad hole"), "min_hole", rules.minHole, 0.05);
    row(maker, tr("Copper ring around a hole"), "min_annular_ring", rules.minAnnularRing, 0);
    row(maker, tr("Wall between holes"), "hole_to_hole", rules.holeToHole, 0);
    row(maker, tr("Mask opening larger than the pad by"), "mask_expansion", rules.maskExpansion, 0);
    row(maker, tr("Paste opening smaller than the pad by"), "paste_shrink", rules.pasteShrink, 0);
    row(maker, tr("Narrowest strip of solder mask"), "mask_bridge", rules.maskBridge, 0);
    row(maker, tr("Other copper to a mask opening"), "mask_to_copper", rules.maskToCopper, 0);
    auto* join = new QCheckBox(tr("Mask openings of one part may join"), rulesPage);
    join->setObjectName(QStringLiteral("mask_bridges_in_parts"));
    join->setChecked(rules.maskBridgesInParts);
    maker->addRow(join);
    row(maker, tr("Thickness of the paste stencil"), "stencil_thickness", rules.stencilThickness, 0);
    row(maker, tr("Narrowest place in poured copper (0 = not checked)"), "min_connection", rules.minConnection, 0);
    row(maker, tr("Silkscreen: least height of a text (0 = not checked)"), "min_text_height", rules.minTextHeight, 0);
    row(maker, tr("Silkscreen: thinnest stroke of a text (0 = not checked)"), "min_text_pen", rules.minTextPen, 0);
    auto* spokes = new QSpinBox(rulesPage);
    spokes->setObjectName(QStringLiteral("min_spokes"));
    spokes->setRange(0, 4);
    spokes->setValue(rules.minSpokes);
    maker->addRow(tr("Spokes that join a pad to its pour, at least"), spokes);
    for (const auto& [label, name, value] : {std::tuple<QString, const char*, double>{tr("Paste opening: least area ratio"), "paste_area_ratio", rules.pasteAreaRatio},
                                             std::tuple<QString, const char*, double>{tr("Paste opening: least width over stencil thickness"), "paste_aspect_ratio", rules.pasteAspectRatio}}) {
        auto* box = new QDoubleSpinBox(rulesPage);
        box->setObjectName(QString::fromLatin1(name));
        box->setRange(0.1, 10);
        box->setDecimals(2);
        box->setSingleStep(0.05);
        box->setValue(value);
        maker->addRow(label, box);
    }
    // The limits of a board maker put into the fields above; nothing is kept until OK.
    auto* profile = new QComboBox(rulesPage);
    profile->setObjectName(QStringLiteral("profile"));
    profile->addItem(tr("Limits of a board maker..."));
    for (const RuleProfile& known : ruleProfiles()) {
        profile->addItem(QString::fromStdString(known.name), QString::fromStdString(known.id));
        profile->setItemData(profile->count() - 1, QString::fromStdString(known.note), Qt::ToolTipRole);
    }
    maker->addRow(profile);
    connect(profile, &QComboBox::activated, this, [this, profile](int index) {
        Rules filled;
        const auto read = [&](const char* name, Coord& value) {
            if (const auto* box = findChild<QDoubleSpinBox*>(QString::fromLatin1(name))) value = fromMm(box->value());
        };
        read("track_width", filled.trackWidth);
        read("via_diameter", filled.viaDiameter);
        read("via_drill", filled.viaDrill);
        if (index <= 0 || !applyRuleProfile(filled, profile->itemData(index).toString().toStdString())) return;
        const std::pair<const char*, Coord> values[] = {
            {"track_width", filled.trackWidth}, {"via_diameter", filled.viaDiameter}, {"via_drill", filled.viaDrill},
            {"clearance", filled.clearance}, {"edge_clearance", filled.edgeClearance}, {"hole_clearance", filled.holeClearance},
            {"silk_clearance", filled.silkClearance}, {"min_track_width", filled.minTrackWidth}, {"min_via_diameter", filled.minViaDiameter},
            {"min_via_drill", filled.minViaDrill}, {"min_hole", filled.minHole}, {"min_annular_ring", filled.minAnnularRing},
            {"hole_to_hole", filled.holeToHole}, {"mask_expansion", filled.maskExpansion}};
        for (const auto& [name, value] : values) {
            if (auto* box = findChild<QDoubleSpinBox*>(QString::fromLatin1(name))) box->setValue(toMm(value));
        }
    });
    auto* viasCovered = new QCheckBox(tr("Vias covered by the solder mask"), rulesPage);
    viasCovered->setObjectName(QStringLiteral("vias_covered"));
    viasCovered->setChecked(rules.viasCovered);
    maker->addRow(viasCovered);
    // Blind and buried vias by their copper layers counted from the front: "1-2, 2-3".
    QStringList spans;
    for (const auto& [first, last] : rules.viaSpans) spans << QStringLiteral("%1-%2").arg(first + 1).arg(last + 1);
    auto* viaSpans = new QLineEdit(spans.join(QStringLiteral(", ")), rulesPage);
    viaSpans->setObjectName(QStringLiteral("via_spans"));
    viaSpans->setPlaceholderText(tr("any"));
    viaSpans->setToolTip(tr("The blind and buried vias the maker drills, by copper layers counted from the front: 1-2, 2-3. "
                            "The autorouter uses them besides through vias; the rule check reports a via between other layers. Empty: any."));
    maker->addRow(tr("Blind and buried vias (layers)"), viaSpans);
    tabs->addTab(scrolled(rulesPage), tr("Rules"));

    rulesLeft->addStretch(1);
    rulesRight->addStretch(1);

    // ---- net classes ------------------------------------------------------------
    auto* classesPage = new QWidget(tabs);
    auto* classesLayout = new QVBoxLayout(classesPage);
    auto* note = new QLabel(tr("A net belongs to the first class one of whose names fits it; * stands for any run of letters "
                               "(GND*, +24V, ETH_*). An empty cell means: as the board rules."), classesPage);
    note->setWordWrap(true);
    classesLayout->addWidget(note);
    m_classes = new QTableWidget(0, 12, classesPage);
    m_classes->setHorizontalHeaderLabels({tr("Class"), tr("Nets"), tr("Clearance"), tr("Track width"), tr("Via diameter"), tr("Via drill"), tr("Impedance (Ω)"), tr("Pair impedance (Ω)"), tr("Coplanar gap"), tr("Pair width"), tr("Pair gap"), tr("Tuning profile")});
    m_classes->horizontalHeaderItem(8)->setToolTip(tr("The tracks of the class on the outer layers run between ground poured this far from their edges (a coplanar waveguide). The pours keep exactly this gap to them and the impedance is counted with it."));
    m_classes->horizontalHeaderItem(7)->setToolTip(tr("The differential impedance the pairs of the class should have. The pair tool lays the two tracks with the gap that gives it, and the rule check compares the gap."));
    m_classes->horizontalHeaderItem(6)->setToolTip(tr("The impedance the tracks of the class should have. The rule check compares each track with the build of the board on the page Layers."));
    m_classes->verticalHeader()->setVisible(false);
    m_classes->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_classes->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_classes->setSelectionBehavior(QAbstractItemView::SelectRows);
    classesLayout->addWidget(m_classes, 1);
    for (const NetClass& netClass : rules.classes) {
        const int at = m_classes->rowCount();
        m_classes->insertRow(at);
        QStringList nets;
        for (const std::string& pattern : netClass.patterns) {
            nets << QString::fromStdString(pattern);
        }
        m_classes->setItem(at, 0, new QTableWidgetItem(QString::fromStdString(netClass.name)));
        m_classes->setItem(at, 1, new QTableWidgetItem(nets.join(QStringLiteral(", "))));
        m_classes->setItem(at, 2, new QTableWidgetItem(cellLength(netClass.clearance)));
        m_classes->setItem(at, 3, new QTableWidgetItem(cellLength(netClass.trackWidth)));
        m_classes->setItem(at, 4, new QTableWidgetItem(cellLength(netClass.viaDiameter)));
        m_classes->setItem(at, 5, new QTableWidgetItem(cellLength(netClass.viaDrill)));
        m_classes->setItem(at, 6, new QTableWidgetItem(netClass.impedance > 0 ? QString::number(netClass.impedance, 'g', 6) : QString()));
        m_classes->setItem(at, 7, new QTableWidgetItem(netClass.diffImpedance > 0 ? QString::number(netClass.diffImpedance, 'g', 6) : QString()));
        m_classes->setItem(at, 8, new QTableWidgetItem(cellLength(netClass.coplanarGap)));
        m_classes->setItem(at, 9, new QTableWidgetItem(cellLength(netClass.pairWidth)));
        m_classes->setItem(at, 10, new QTableWidgetItem(cellLength(netClass.pairGap)));
        m_classes->setItem(at, 11, new QTableWidgetItem(QString::fromStdString(netClass.tuningProfile)));
    }
    auto* classButtons = new QHBoxLayout;
    auto* addButton = new QPushButton(tr("Add Class"), classesPage);
    auto* removeButton = new QPushButton(tr("Remove Class"), classesPage);
    classButtons->addWidget(addButton);
    classButtons->addWidget(removeButton);
    classButtons->addStretch(1);
    // The nets of the board, to see what there is to put into classes.
    QStringList names;
    for (std::size_t net = 1; net < board.nets.size(); ++net) {
        names << QString::fromStdString(board.nets[net].name);
    }
    auto* nets = new QLabel(names.isEmpty() ? QString() : tr("Nets of the board: %1").arg(names.join(QStringLiteral(", "))), classesPage);
    nets->setWordWrap(true);
    nets->setTextInteractionFlags(Qt::TextSelectableByMouse);
    classesLayout->addLayout(classButtons);
    classesLayout->addWidget(nets);
    // Clearances between two sides, as text.
    auto* pairNote = new QLabel(tr("Clearances between nets, one on a line: HV_* : GND = 2.5 (mm). A side is the name of a net, a pattern with * and ?, or a class as @NAME. "
                                   "Such a clearance stands in place of those of the classes, wider or tighter; the first line that fits counts."), classesPage);
    pairNote->setWordWrap(true);
    auto* pairText = new QPlainTextEdit(QString::fromStdString(ctrleda::core::pairClearanceText(rules.pairClearances)), classesPage);
    pairText->setObjectName(QStringLiteral("pair_clearances"));
    pairText->setMaximumHeight(90);
    classesLayout->addWidget(pairNote);
    classesLayout->addWidget(pairText);
    connect(addButton, &QPushButton::clicked, this, &BoardSetup::addClass);
    connect(removeButton, &QPushButton::clicked, this, [this] {
        if (m_classes->currentRow() >= 0) {
            m_classes->removeRow(m_classes->currentRow());
        }
    });
    tabs->addTab(scrolled(classesPage), tr("Net Classes"));

    m_custom = new RulesPage(board, tabs);
    tabs->addTab(m_custom, tr("Rules with Conditions"));

    // ---- what the check reports ---------------------------------------------------
    auto* checksPage = new QWidget(tabs);
    auto* checksLayout = new QVBoxLayout(checksPage);
    m_checks = new QTableWidget(0, 2, checksPage);
    m_checks->setHorizontalHeaderLabels({tr("Finding"), tr("Counts as")});
    m_checks->verticalHeader()->setVisible(false);
    m_checks->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_checks->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_checks->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_checks->setSelectionMode(QAbstractItemView::NoSelection);
    for (const ctrleda::drc::CheckType& known : ctrleda::drc::checkTypes()) {
        const int at = m_checks->rowCount();
        m_checks->insertRow(at);
        auto* meaning = new QTableWidgetItem(tr(known.meaning));
        meaning->setData(Qt::UserRole, QString::fromLatin1(known.type));
        m_checks->setItem(at, 0, meaning);
        auto* weight = new QComboBox(m_checks);
        weight->setObjectName(QStringLiteral("weight_") + QString::fromLatin1(known.type));
        weight->addItems({tr("Error"), tr("Warning"), tr("Ignore")});
        weight->setCurrentIndex(static_cast<int>(ctrleda::drc::severityOf(board, known.type)));
        m_checks->setCellWidget(at, 1, weight);
    }
    // Those of the schematic after them.
    const auto heading = [this](const QString& text) {
        const int at = m_checks->rowCount();
        m_checks->insertRow(at);
        auto* title = new QTableWidgetItem(text);
        QFont bold = title->font();
        bold.setBold(true);
        title->setFont(bold);
        m_checks->setItem(at, 0, title);
    };
    heading(tr("Schematic"));
    for (const SchCheckType& known : schematicCheckTypes()) {
        const int at = m_checks->rowCount();
        m_checks->insertRow(at);
        auto* meaning = new QTableWidgetItem(tr(known.meaning));
        meaning->setData(Qt::UserRole, QString::fromLatin1(known.type));
        m_checks->setItem(at, 0, meaning);
        auto* weight = new QComboBox(m_checks);
        weight->setObjectName(QStringLiteral("weight_") + QString::fromLatin1(known.type));
        weight->addItems({tr("Error"), tr("Warning"), tr("Ignore")});
        weight->setCurrentIndex(static_cast<int>(schematicSeverityOf(rules, known.type)));
        m_checks->setCellWidget(at, 1, weight);
    }
    checksLayout->addWidget(m_checks);
    tabs->addTab(scrolled(checksPage), tr("Rule Check"));

    // How fast signals run and how wide their tracks are, a profile at a time.
    auto* profilesPage = new QWidget(tabs);
    auto* profilesLayout = new QVBoxLayout(profilesPage);
    auto* profilesNote = new QLabel(tr("What a manufacturer or a field solver says of tracks: how wide, how far apart in a pair, and how fast a signal runs. A class of nets names its profile in the column Tuning Profile; what is left empty is counted from the build of the board."), profilesPage);
    profilesNote->setWordWrap(true);
    profilesLayout->addWidget(profilesNote);
    m_profiles = rules.tuningProfiles;
    m_profile = new QComboBox(profilesPage);
    m_profile->setObjectName(QStringLiteral("tuningProfile"));
    m_profile->setEditable(true);
    m_profile->setInsertPolicy(QComboBox::NoInsert);
    for (const TuningProfile& one : m_profiles) m_profile->addItem(QString::fromStdString(one.name));
    auto* moreProfile = new QPushButton(tr("New Profile"), profilesPage);
    moreProfile->setObjectName(QStringLiteral("addProfile"));
    auto* lessProfile = new QPushButton(tr("Remove"), profilesPage);
    auto* countProfile = new QPushButton(tr("Fill In from the Build"), profilesPage);
    countProfile->setObjectName(QStringLiteral("countProfile"));
    countProfile->setToolTip(tr("Writes the widths and the gaps that give the impedance on each layer, and how fast signals run there, by the layers of the board"));
    auto* profileRow = new QHBoxLayout;
    profileRow->addWidget(m_profile, 1);
    for (QPushButton* button : {moreProfile, lessProfile, countProfile}) profileRow->addWidget(button);
    profilesLayout->addLayout(profileRow);
    m_profileTable = new QTableWidget(board.copperLayers, 4, profilesPage);
    m_profileTable->setObjectName(QStringLiteral("profileLayers"));
    m_profileTable->setHorizontalHeaderLabels({tr("Layer"), tr("Width") + QStringLiteral(" (") + LengthBox::units() + QLatin1Char(')'), tr("Gap") + QStringLiteral(" (") + LengthBox::units() + QLatin1Char(')'), tr("ps per mm")});
    m_profileTable->verticalHeader()->hide();
    m_profileTable->horizontalHeader()->setStretchLastSection(true);
    profilesLayout->addWidget(m_profileTable, 1);
    auto* profileForm = new QFormLayout;
    m_profilePair = new QCheckBox(tr("Of differential pairs"), profilesPage);
    m_profilePair->setObjectName(QStringLiteral("profilePair"));
    profileForm->addRow(m_profilePair);
    const auto number = [&](QDoubleSpinBox*& box, const char* name, const QString& label, const QString& unit) {
        box = new QDoubleSpinBox(profilesPage);
        box->setObjectName(QLatin1String(name));
        box->setRange(0, 1000), box->setDecimals(3), box->setSuffix(QLatin1Char(' ') + unit);
        profileForm->addRow(label, box);
    };
    number(m_profileNumbers[0], "profileImpedance", tr("Impedance"), QStringLiteral("\u03a9"));
    number(m_profileNumbers[1], "profileVia", tr("Through a via"), tr("ps per mm"));
    number(m_profileNumbers[2], "profileBridge", tr("Over a part in series"), tr("ps per mm"));
    m_profileVias = new QLineEdit(profilesPage);
    m_profileVias->setObjectName(QStringLiteral("profileVias"));
    m_profileVias->setPlaceholderText(QStringLiteral("F.Cu - In1.Cu = 1.2; F.Cu - B.Cu = 9.5"));
    m_profileVias->setToolTip(tr("Vias between two layers that take another time, in ps"));
    profileForm->addRow(tr("Vias of their own (ps)"), m_profileVias);
    profilesLayout->addLayout(profileForm);
    for (int layer = 0; layer < board.copperLayers; ++layer) m_layerNames << QString::fromStdString(board.layerName(layer));
    showProfile(m_profiles.empty() ? -1 : 0);
    connect(m_profile, &QComboBox::activated, this, [this](int index) { keepProfile(), showProfile(index); });
    connect(moreProfile, &QPushButton::clicked, this, [this] {
        keepProfile();
        TuningProfile one;
        for (int n = 1; one.name.empty() || std::any_of(m_profiles.begin(), m_profiles.end(), [&](const TuningProfile& other) { return other.name == one.name; }); ++n) one.name = tr("Profile %1").arg(n).toStdString();
        m_profiles.push_back(one);
        m_profile->addItem(QString::fromStdString(one.name));
        showProfile(static_cast<int>(m_profiles.size()) - 1);
    });
    connect(lessProfile, &QPushButton::clicked, this, [this] {
        if (m_shownProfile < 0) return;
        m_profiles.erase(m_profiles.begin() + m_shownProfile);
        m_profile->removeItem(m_shownProfile);
        const int next = std::min(m_shownProfile, static_cast<int>(m_profiles.size()) - 1);
        m_shownProfile = -1;
        showProfile(next);
    });
    connect(countProfile, &QPushButton::clicked, this, [this, board] {
        if (m_shownProfile < 0) return;
        const double ohms = m_profileNumbers[0]->value();
        for (int layer = 0; layer < board.copperLayers; ++layer) {
            const bool pair = m_profilePair->isChecked();
            Coord width = lengthIn(m_profileTable, layer, 1);
            // A pair takes the width it has, or the usual one, and gets its gap by it.
            if (!pair && ohms > 0) if (const Coord fits = widthForImpedance(board, layer, ohms); fits > 0) width = fits;
            if (width <= 0) width = board.rules.trackWidth;
            m_profileTable->item(layer, 1)->setText(cellLength(width));
            if (pair && ohms > 0) if (const Coord gap = pairGapForImpedance(board, layer, width, ohms, 0); gap > 0) m_profileTable->item(layer, 2)->setText(cellLength(gap));
            m_profileTable->item(layer, 3)->setText(QString::number(delayPerMm(board, layer, width), 'f', 3));
        }
    });
    tabs->addTab(scrolled(profilesPage), tr("Tuning Profiles"));

    // Chains of nets through parts in series.
    auto* chainsPage = new QWidget(tabs);
    auto* chainsLayout = new QVBoxLayout(chainsPage);
    auto* chainsNote = new QLabel(tr("Nets that carry one signal through resistors, capacitors or coils in series. Rules with conditions limit the whole of it: its length from end to end, what branches off, the copper under it. The ends are pads, such as U1.3."), chainsPage);
    chainsNote->setWordWrap(true);
    chainsLayout->addWidget(chainsNote);
    m_chains = new QTableWidget(0, 7, chainsPage);
    m_chains->setObjectName(QStringLiteral("netChains"));
    m_chains->setHorizontalHeaderLabels({tr("Name"), tr("Nets"), tr("From"), tr("To"), tr("Class of chains"), tr("Net class"), tr("Now")});
    m_chains->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_chains->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    const auto chainRow = [this, board](const NetChain& one) {
        const int row = m_chains->rowCount();
        m_chains->insertRow(row);
        QStringList names;
        for (const std::string& net : one.nets) names << QString::fromStdString(net);
        const QString texts[] = {QString::fromStdString(one.name), names.join(QStringLiteral(", ")), QString::fromStdString(one.from), QString::fromStdString(one.to), QString::fromStdString(one.kind), QString::fromStdString(one.netClass)};
        for (int column = 0; column < 6; ++column) m_chains->setItem(row, column, new QTableWidgetItem(texts[column]));
        QString now;
        if (!one.nets.empty()) {
            const ChainPath path = chainPath(board, one);
            now = tr("%1 mm, %2 ps").arg(path.length / 1e6, 0, 'f', 2).arg(path.delay, 0, 'f', 1);
            if (path.status == ChainPath::Status::NoEnds) now += QStringLiteral(" - ") + tr("no ends");
            if (path.status == ChainPath::Status::Open) now += QStringLiteral(" - ") + tr("not joined yet");
            if (path.status == ChainPath::Status::Loop) now += QStringLiteral(" - ") + tr("runs in a ring");
            if (!path.stubs.empty()) now += QStringLiteral(", ") + tr("branches: %1").arg(path.stubs.size());
        }
        auto* measured = new QTableWidgetItem(now);
        measured->setFlags(Qt::ItemIsEnabled);
        m_chains->setItem(row, 6, measured);
    };
    for (const NetChain& one : rules.netChains) chainRow(one);
    chainsLayout->addWidget(m_chains, 1);
    auto* chainButtons = new QHBoxLayout;
    auto* moreChain = new QPushButton(tr("Add a Chain"), chainsPage);
    moreChain->setObjectName(QStringLiteral("addChain"));
    connect(moreChain, &QPushButton::clicked, this, [chainRow] { chainRow({}); });
    auto* findChains = new QPushButton(tr("Find Chains"), chainsPage);
    findChains->setObjectName(QStringLiteral("findChains"));
    findChains->setToolTip(tr("Adds the signals that go on through a part in series and are in no chain yet"));
    connect(findChains, &QPushButton::clicked, this, [this, board, chainRow] {
        Board now = board;
        now.rules.netChains = chains();
        for (const NetChain& one : possibleChains(now)) chainRow(one);
    });
    auto* lessChain = new QPushButton(tr("Remove"), chainsPage);
    connect(lessChain, &QPushButton::clicked, this, [this] { if (m_chains->currentRow() >= 0) m_chains->removeRow(m_chains->currentRow()); });
    for (QPushButton* button : {moreChain, findChains, lessChain}) chainButtons->addWidget(button);
    chainButtons->addStretch(1);
    chainsLayout->addLayout(chainButtons);
    tabs->addTab(scrolled(chainsPage), tr("Net Chains"));

    // Classes of parts, for rules with conditions.
    auto* partsPage = new QWidget(tabs);
    auto* partsLayout = new QVBoxLayout(partsPage);
    auto* partsNote = new QLabel(tr("Parts that belong to a class, for rules with conditions: A.hasComponentClass('POWER'). What is written in a row must all be so; rows of one name add up. A part of the schematic can also name its class in the field Component Class, or stand in a rule area."), partsPage);
    partsNote->setWordWrap(true);
    partsLayout->addWidget(partsNote);
    m_partClasses = new QTableWidget(0, 8, partsPage);
    m_partClasses->setObjectName(QStringLiteral("partClasses"));
    m_partClasses->setHorizontalHeaderLabels({tr("Class"), tr("References"), tr("Footprint"), tr("Side"), tr("Rotation"), tr("Sheet"), tr("Field = value"), tr("Condition")});
    m_partClasses->horizontalHeader()->setStretchLastSection(true);
    const auto partRow = [this](const PartClass& one) {
        const int row = m_partClasses->rowCount();
        m_partClasses->insertRow(row);
        const std::string* texts[] = {&one.name, &one.references, &one.footprint, nullptr, &one.rotation, &one.sheet, &one.field, &one.condition};
        for (int column = 0; column < 8; ++column) if (texts[column]) m_partClasses->setItem(row, column, new QTableWidgetItem(QString::fromStdString(*texts[column])));
        auto* side = new QComboBox(m_partClasses);
        side->addItems({QString(), tr("front"), tr("back")});
        side->setCurrentIndex(one.side == "front" ? 1 : one.side == "back" ? 2 : 0);
        m_partClasses->setCellWidget(row, 3, side);
    };
    for (const PartClass& one : rules.partClasses) partRow(one);
    partsLayout->addWidget(m_partClasses);
    auto* partButtons = new QHBoxLayout;
    auto* morePart = new QPushButton(tr("Add a Class"), partsPage);
    morePart->setObjectName(QStringLiteral("addPartClass"));
    connect(morePart, &QPushButton::clicked, this, [partRow] { partRow({}); });
    auto* lessPart = new QPushButton(tr("Remove"), partsPage);
    connect(lessPart, &QPushButton::clicked, this, [this] { if (m_partClasses->currentRow() >= 0) m_partClasses->removeRow(m_partClasses->currentRow()); });
    partButtons->addWidget(morePart);
    partButtons->addWidget(lessPart);
    partButtons->addStretch(1);
    partsLayout->addLayout(partButtons);
    m_sheetClasses = new QCheckBox(tr("The parts of every sheet are a class with the name of the sheet"), partsPage);
    m_sheetClasses->setObjectName(QStringLiteral("sheetClasses"));
    m_sheetClasses->setChecked(rules.sheetsAreClasses);
    partsLayout->addWidget(m_sheetClasses);
    tabs->addTab(scrolled(partsPage), tr("Classes of Parts"));

    // Which kinds of pins may be joined: a click on a square goes from fine to a warning, an error and back.
    auto* pairsPage = new QWidget(tabs);
    auto* pairsLayout = new QVBoxLayout(pairsPage);
    auto* pairsNote = new QLabel(tr("What it means that two kinds of pins are on one net of the schematic. Click a square to change it."), pairsPage);
    pairsNote->setWordWrap(true);
    pairsLayout->addWidget(pairsNote);
    m_pinPairs = rules.pinPairs;
    const std::vector<PinType>& kinds = pinPairTypes();
    const int count = static_cast<int>(kinds.size());
    auto* table = new QTableWidget(count, count, pairsPage);
    table->setObjectName(QStringLiteral("pinPairs"));
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    const auto nameOf = [this](PinType type) {
        switch (type) {
            case PinType::Input: return tr("Input");
            case PinType::Output: return tr("Output");
            case PinType::Bidirectional: return tr("Bidirectional");
            case PinType::TriState: return tr("Tri-state");
            case PinType::Passive: return tr("Passive");
            case PinType::PowerIn: return tr("Supply input");
            case PinType::PowerOut: return tr("Supply output");
            case PinType::OpenCollector: return tr("Open collector");
            default: return tr("Unspecified");
        }
    };
    QStringList pinKinds;
    for (const PinType type : kinds) pinKinds << nameOf(type);
    table->setHorizontalHeaderLabels(pinKinds);
    table->setVerticalHeaderLabels(pinKinds);
    const auto paint = [this, table, kinds, count] {
        for (int row = 0; row < count; ++row) {
            for (int column = 0; column < count; ++column) {
                QTableWidgetItem* item = table->item(row, column);
                if (!item) table->setItem(row, column, item = new QTableWidgetItem);
                if (column > row) {   // the other half says the same
                    item->setFlags(Qt::NoItemFlags);
                    continue;
                }
                const Severity weight = pinPairWeight(m_pinPairs, kinds[static_cast<std::size_t>(row)], kinds[static_cast<std::size_t>(column)]);
                item->setText(weight == Severity::Error ? tr("Error") : weight == Severity::Warning ? tr("Warning") : QStringLiteral("\u2013"));
                item->setTextAlignment(Qt::AlignCenter);
                item->setForeground(weight == Severity::Error ? QColor(0xe0, 0x50, 0x50) : weight == Severity::Warning ? QColor(0xd9, 0x9a, 0x2b) : table->palette().color(QPalette::Text));
                QFont font = table->font();   // one that is not as usual stands out
                font.setBold(weight != usualPinPairWeight(kinds[static_cast<std::size_t>(row)], kinds[static_cast<std::size_t>(column)]));
                item->setFont(font);
            }
        }
    };
    paint();
    connect(table, &QTableWidget::cellClicked, this, [this, kinds, paint](int row, int column) {
        if (column > row) return;
        const PinType a = kinds[static_cast<std::size_t>(row)], b = kinds[static_cast<std::size_t>(column)];
        const Severity now = pinPairWeight(m_pinPairs, a, b);
        setPinPairWeight(m_pinPairs, a, b, now == Severity::Ignore ? Severity::Warning : now == Severity::Warning ? Severity::Error : Severity::Ignore);
        paint();
    });
    auto* usualPairs = new QPushButton(tr("As Usual"), pairsPage);
    usualPairs->setObjectName(QStringLiteral("usualPinPairs"));
    connect(usualPairs, &QPushButton::clicked, this, [this, paint] {
        m_pinPairs.clear();
        paint();
    });
    table->resizeColumnsToContents();
    pairsLayout->addWidget(table);
    pairsLayout->addWidget(usualPairs, 0, Qt::AlignLeft);
    tabs->addTab(scrolled(pairsPage), tr("Pins Together"));

    // What each copper layer is for when tracks are routed by themselves.
    auto* layersPage = new QWidget(this);
    auto* layersForm = new QFormLayout(layersPage);
    for (int layer = 0; layer < board.copperLayers; ++layer) {
        auto* use = new QComboBox(layersPage);
        use->setObjectName(QStringLiteral("layer_use_%1").arg(layer));
        use->addItems({tr("Any tracks"), tr("Horizontal tracks"), tr("Vertical tracks"), tr("Power (signals only when there is no other way)"), tr("Plane (no signals, only vias)")});
        use->setCurrentIndex(layer < static_cast<int>(board.rules.layerUse.size()) ? static_cast<int>(board.rules.layerUse[static_cast<std::size_t>(layer)]) : 0);
        layersForm->addRow(QString::fromStdString(board.layerName(layer)), use);
    }
    layersForm->addRow(new QLabel(tr("The autorouter keeps to this: a track against the direction of its layer costs double,\n"
                                     "so the layers cross each other and block each other less."), layersPage));

    // What the board is built of, from the front to the back.
    m_stack = new QTableWidget(0, 6, layersPage);
    m_stack->setObjectName(QStringLiteral("stackup"));
    m_stack->setHorizontalHeaderLabels({tr("Layer"), tr("Kind"), tr("Thickness (mm)"), tr("Permittivity"), tr("Loss tangent"), tr("Measured at (GHz)")});
    m_stack->setToolTip(tr("With a loss tangent and the frequency both were measured at, a dielectric changes with the frequency as real ones do (Djordjevic and Sarkar)"));
    m_stack->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_stack->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_stack->verticalHeader()->hide();
    auto* total = new QLabel(layersPage);
    total->setObjectName(QStringLiteral("stackTotal"));
    auto* usual = new QPushButton(tr("Usual Build"), layersPage);
    usual->setObjectName(QStringLiteral("usualStack"));
    usual->setToolTip(tr("The usual build for this number of layers and this thickness of the board"));
    connect(usual, &QPushButton::clicked, this, &BoardSetup::usualStack);
    const auto sum = [this, total] {
        Coord whole = 0;
        for (int at = 0; at < m_stack->rowCount(); ++at) whole += lengthIn(m_stack, at, 2);
        total->setText(tr("Thickness of the board: %1 mm").arg(QString::number(toMm(whole), 'g', 9)));
    };
    connect(m_stack, &QTableWidget::itemChanged, this, sum);
    showStack(stackupOf(board));
    sum();
    layersForm->addRow(new QLabel(tr("What the board is built of, from the front to the back. The impedance calculator takes it from here."), layersPage));
    layersForm->addRow(m_stack);
    auto* stackRow = new QHBoxLayout;
    stackRow->addWidget(total, 1);
    stackRow->addWidget(usual);
    layersForm->addRow(stackRow);
    m_signals = new QDoubleSpinBox(layersPage);
    m_signals->setObjectName(QStringLiteral("signalFrequency"));
    m_signals->setRange(0, 1000);
    m_signals->setDecimals(3);
    m_signals->setSuffix(tr(" GHz"));
    m_signals->setSpecialValueText(tr("As the dielectrics were measured"));
    m_signals->setValue(board.signalFrequency / 1e9);
    m_signals->setToolTip(tr("Impedances and delays are counted with the dielectrics as they are at this frequency"));
    layersForm->addRow(tr("Frequency of the signals"), m_signals);
    tabs->addTab(scrolled(layersPage), tr("Layers"));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    outer->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        QString problem;
        this->rules(&problem);
        if (problem.isEmpty()) this->stackup(&problem);
        if (problem.isEmpty()) {
            accept();
        } else {
            QMessageBox::warning(this, tr("Board Setup"), problem);
        }
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void BoardSetup::showStack(const std::vector<Board::StackLayer>& stack) {
    const QSignalBlocker quiet(m_stack);
    m_stack->setRowCount(static_cast<int>(stack.size()));
    for (int at = 0; at < m_stack->rowCount(); ++at) {
        const Board::StackLayer& layer = stack[static_cast<std::size_t>(at)];
        auto* name = new QTableWidgetItem(QString::fromStdString(layer.name));
        auto* kind = new QTableWidgetItem(layer.copper ? tr("Copper") : tr("Dielectric"));
        kind->setData(Qt::UserRole, layer.copper);
        kind->setFlags(kind->flags() & ~Qt::ItemIsEditable);
        auto* epsilon = new QTableWidgetItem(layer.copper ? QString() : QString::number(layer.epsilon, 'g', 6));
        auto* loss = new QTableWidgetItem(layer.loss > 0 ? QString::number(layer.loss, 'g', 6) : QString());
        auto* measured = new QTableWidgetItem(layer.measuredAt > 0 ? QString::number(layer.measuredAt / 1e9, 'g', 9) : QString());
        if (layer.copper) {
            for (QTableWidgetItem* none : {loss, measured}) none->setFlags(none->flags() & ~Qt::ItemIsEditable);
            // The copper layers are those of the board; only what lies between them has a name to give.
            name->setFlags(name->flags() & ~Qt::ItemIsEditable);
            epsilon->setFlags(epsilon->flags() & ~Qt::ItemIsEditable);
        }
        m_stack->setItem(at, 0, name);
        m_stack->setItem(at, 1, kind);
        m_stack->setItem(at, 2, new QTableWidgetItem(QString::number(toMm(layer.thickness), 'g', 9)));
        m_stack->setItem(at, 3, epsilon);
        m_stack->setItem(at, 4, loss);
        m_stack->setItem(at, 5, measured);
    }
}

void BoardSetup::usualStack() {
    showStack(defaultStackup(m_copperLayers, m_thickness));
    emit m_stack->itemChanged(m_stack->item(0, 0));
}

std::vector<Board::StackLayer> BoardSetup::stackup(QString* problem) const {
    std::vector<Board::StackLayer> stack;
    for (int at = 0; at < m_stack->rowCount(); ++at) {
        Board::StackLayer layer;
        layer.copper = m_stack->item(at, 1)->data(Qt::UserRole).toBool();
        layer.name = m_stack->item(at, 0)->text().trimmed().toStdString();
        layer.thickness = lengthIn(m_stack, at, 2);
        const QString shown = QString::fromStdString(layer.name.empty() ? std::to_string(at + 1) : layer.name);
        if (!layer.copper) {
            bool fine = false;
            const double epsilon = m_stack->item(at, 3)->text().trimmed().replace(',', '.').toDouble(&fine);
            layer.epsilon = fine ? epsilon : 0;
            if (problem && layer.epsilon < 1) *problem = tr("Build of the board: the dielectric %1 needs a permittivity of 1 at least.").arg(shown);
            // Nothing written: not known.
            const auto number = [&](int column, double most) {
                const QString text = m_stack->item(at, column)->text().trimmed().replace(',', '.');
                bool read = false;
                const double value = text.toDouble(&read);
                if (problem && !text.isEmpty() && (!read || value < 0 || value > most)) *problem = tr("Build of the board: the dielectric %1 needs a loss tangent from 0 to 1 and a frequency from 0 to 1000 GHz.").arg(shown);
                return read && value >= 0 && value <= most ? value : 0.0;
            };
            layer.loss = number(4, 1), layer.measuredAt = number(5, 1000) * 1e9;
        }
        if (problem && layer.thickness <= 0) *problem = tr("Build of the board: the layer %1 needs a thickness.").arg(shown);
        stack.push_back(layer);
    }
    if (stack == m_stackBefore) return m_stackBefore;
    if (stack == defaultStackup(m_copperLayers, m_thickness)) return {};
    return stack;
}

double BoardSetup::signalFrequency() const { return m_signals->value() * 1e9; }

QDoubleSpinBox* BoardSetup::length(const QString& name) const { return findChild<QDoubleSpinBox*>(name); }

QComboBox* BoardSetup::weightOf(const QString& type) const { return findChild<QComboBox*>(QStringLiteral("weight_") + type); }

void BoardSetup::addClass() {
    const int at = m_classes->rowCount();
    m_classes->insertRow(at);
    m_classes->setItem(at, 0, new QTableWidgetItem(tr("Class %1").arg(at + 1)));
    for (int column = 1; column < m_classes->columnCount(); ++column) {
        m_classes->setItem(at, column, new QTableWidgetItem);
    }
    m_classes->setCurrentCell(at, 0);
}

std::vector<NetChain> BoardSetup::chains() const {
    std::vector<NetChain> list;
    for (int row = 0; row < m_chains->rowCount(); ++row) {
        const auto of = [&](int column) { return m_chains->item(row, column) ? m_chains->item(row, column)->text().trimmed() : QString(); };
        NetChain one{of(0).toStdString(), of(4).toStdString(), of(5).toStdString(), {}, of(2).toStdString(), of(3).toStdString()};
        for (const QString& net : of(1).split(QRegularExpression(QStringLiteral("\\s*[,;]\\s*")), Qt::SkipEmptyParts)) one.nets.push_back(net.toStdString());
        if (one.nets.empty()) continue;
        if (one.name.empty()) one.name = one.nets.front();
        list.push_back(std::move(one));
    }
    return list;
}

// What the page says goes into the profile it shows.
void BoardSetup::keepProfile() {
    if (m_shownProfile < 0 || m_shownProfile >= static_cast<int>(m_profiles.size())) return;
    TuningProfile& one = m_profiles[static_cast<std::size_t>(m_shownProfile)];
    if (const std::string name = m_profile->currentText().trimmed().toStdString(); !name.empty() && m_profile->currentIndex() == m_shownProfile) {
        one.name = name;
        m_profile->setItemText(m_shownProfile, QString::fromStdString(name));
    }
    one.pair = m_profilePair->isChecked(), one.impedance = m_profileNumbers[0]->value(), one.viaDelay = m_profileNumbers[1]->value(), one.bridgeDelay = m_profileNumbers[2]->value();
    one.layers.clear();
    for (int layer = 0; layer < m_profileTable->rowCount(); ++layer) {
        const TuningProfile::Layer there{layer, lengthIn(m_profileTable, layer, 1), lengthIn(m_profileTable, layer, 2), std::max(0.0, m_profileTable->item(layer, 3)->text().trimmed().replace(',', '.').toDouble())};
        if (there.width > 0 || there.gap > 0 || there.delay > 0) one.layers.push_back(there);
    }
    one.vias.clear();
    for (const QString& entry : m_profileVias->text().split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QRegularExpressionMatch said = QRegularExpression(QStringLiteral("^\\s*(\\S+)\\s+-\\s+(\\S+)\\s*=\\s*([0-9.,]+)")).match(entry);
        const int from = static_cast<int>(m_layerNames.indexOf(said.captured(1))), to = static_cast<int>(m_layerNames.indexOf(said.captured(2)));
        if (said.hasMatch() && from >= 0 && to >= 0) one.vias.push_back({from, to, said.captured(3).replace(',', '.').toDouble()});
    }
}

void BoardSetup::showProfile(int index) {
    m_shownProfile = index;
    const TuningProfile one = index >= 0 ? m_profiles[static_cast<std::size_t>(index)] : TuningProfile{};
    const QSignalBlocker quiet(m_profile);
    m_profile->setCurrentIndex(index);
    if (index < 0) m_profile->setEditText(QString());
    for (QWidget* widget : std::initializer_list<QWidget*>{m_profile, m_profileTable, m_profilePair, m_profileNumbers[0], m_profileNumbers[1], m_profileNumbers[2], m_profileVias}) widget->setEnabled(index >= 0);
    for (int layer = 0; layer < m_profileTable->rowCount(); ++layer) {
        const TuningProfile::Layer* there = one.on(layer);
        auto* name = new QTableWidgetItem(m_layerNames.value(layer));
        name->setFlags(Qt::ItemIsEnabled);
        m_profileTable->setItem(layer, 0, name);
        m_profileTable->setItem(layer, 1, new QTableWidgetItem(cellLength(there ? there->width : 0)));
        m_profileTable->setItem(layer, 2, new QTableWidgetItem(cellLength(there ? there->gap : 0)));
        m_profileTable->setItem(layer, 3, new QTableWidgetItem(there && there->delay > 0 ? QString::number(there->delay) : QString()));
    }
    m_profilePair->setChecked(one.pair);
    m_profileNumbers[0]->setValue(one.impedance), m_profileNumbers[1]->setValue(one.viaDelay), m_profileNumbers[2]->setValue(one.bridgeDelay);
    QStringList vias;
    for (const TuningProfile::Via& via : one.vias) vias << QStringLiteral("%1 - %2 = %3").arg(m_layerNames.value(via.from), m_layerNames.value(via.to)).arg(via.delay);
    m_profileVias->setText(vias.join(QStringLiteral("; ")));
}

Rules BoardSetup::rules(QString* problem) const {
    Rules rules = m_before;
    const auto value = [&](const char* name) { return fromMm(length(QString::fromLatin1(name))->value()); };
    rules.trackWidth = value("track_width");
    rules.viaDiameter = value("via_diameter");
    rules.viaDrill = value("via_drill");
    rules.clearance = value("clearance");
    rules.edgeClearance = value("edge_clearance");
    rules.holeClearance = value("hole_clearance");
    rules.silkClearance = value("silk_clearance");
    rules.courtyardClearance = value("courtyard_clearance");
    rules.diffPairSkew = value("diff_pair_skew");
    rules.diffPairGap = value("diff_pair_gap");
    rules.pairWidth = value("pair_width");
    rules.pairGap = value("pair_gap");
    rules.diffPairUncoupled = value("diff_pair_uncoupled");
    rules.neckWidth = value("neck_width");
    rules.neckLength = value("neck_length");
    rules.microViaDiameter = value("micro_via_diameter");
    rules.microViaDrill = value("micro_via_drill");
    if (problem && ((rules.microViaDiameter > 0) != (rules.microViaDrill > 0) || (rules.microViaDrill > 0 && rules.microViaDrill >= rules.microViaDiameter))) {
        *problem = tr("A micro via needs a diameter and a smaller drill, or neither.");
    }
    if (const auto* covered = findChild<QCheckBox*>(QStringLiteral("vias_covered"))) rules.viasCovered = covered->isChecked();
    if (const auto* spans = findChild<QLineEdit*>(QStringLiteral("via_spans"))) {
        rules.viaSpans.clear();
        for (const QString& part : spans->text().split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts)) {
            const QRegularExpressionMatch pair = QRegularExpression(QStringLiteral("^(\\d+)-(\\d+)$")).match(part);
            int first = pair.hasMatch() ? pair.captured(1).toInt() - 1 : -1, last = pair.hasMatch() ? pair.captured(2).toInt() - 1 : -1;
            if (first > last) std::swap(first, last);
            if (first < 0 || last >= m_copperLayers || first == last || (first == 0 && last == m_copperLayers - 1)) {
                if (problem) *problem = tr("Blind and buried vias are pairs of two different copper layers of the board, not both outer ones, like 1-2, 2-3: %1").arg(part);
                continue;
            }
            if (std::find(rules.viaSpans.begin(), rules.viaSpans.end(), std::pair{first, last}) == rules.viaSpans.end()) rules.viaSpans.push_back({first, last});
        }
    }
    rules.minTrackWidth = value("min_track_width");
    rules.minViaDiameter = value("min_via_diameter");
    rules.minViaDrill = value("min_via_drill");
    rules.minHole = value("min_hole");
    rules.minAnnularRing = value("min_annular_ring");
    rules.holeToHole = value("hole_to_hole");
    rules.maskExpansion = value("mask_expansion");
    rules.pasteShrink = value("paste_shrink");
    rules.maskBridge = value("mask_bridge");
    rules.maskToCopper = value("mask_to_copper");
    if (const auto* join = findChild<QCheckBox*>(QStringLiteral("mask_bridges_in_parts"))) rules.maskBridgesInParts = join->isChecked();
    rules.stencilThickness = value("stencil_thickness");
    rules.minConnection = value("min_connection");
    rules.minTextHeight = value("min_text_height");
    rules.minTextPen = value("min_text_pen");
    if (const auto* spokes = findChild<QSpinBox*>(QStringLiteral("min_spokes"))) rules.minSpokes = spokes->value();
    try {
        setCustomRules(rules, m_custom->text().toStdString());
    } catch (const std::exception& error) {
        if (problem) *problem = tr("The rules cannot be read: %1").arg(QString::fromUtf8(error.what()));
    }
    rules.pasteAreaRatio = length(QStringLiteral("paste_area_ratio"))->value();
    rules.pasteAspectRatio = length(QStringLiteral("paste_aspect_ratio"))->value();
    rules.layerUse.clear();
    for (int layer = 0;; ++layer) {
        const auto* use = findChild<QComboBox*>(QStringLiteral("layer_use_%1").arg(layer));
        if (!use) break;
        rules.layerUse.push_back(static_cast<ctrleda::core::LayerUse>(use->currentIndex()));
    }
    if (std::all_of(rules.layerUse.begin(), rules.layerUse.end(), [](ctrleda::core::LayerUse use) { return use == ctrleda::core::LayerUse::Any; })) rules.layerUse.clear();
    if (problem && rules.viaDrill >= rules.viaDiameter) {
        *problem = tr("The via drill must be smaller than the via diameter.");
    }

    if (const auto* pairText = findChild<QPlainTextEdit*>(QStringLiteral("pair_clearances"))) {
        int badLine = 0;
        if (!ctrleda::core::parsePairClearances(pairText->toPlainText().toStdString(), rules.pairClearances, nullptr, &badLine) && problem) {
            *problem = tr("Clearances between nets: line %1 cannot be read. Write it like HV_* : GND = 2.5").arg(badLine);
        }
    }
    rules.classes.clear();
    for (int at = 0; at < m_classes->rowCount(); ++at) {
        NetClass netClass;
        netClass.name = m_classes->item(at, 0) ? m_classes->item(at, 0)->text().trimmed().toStdString() : std::string();
        const QString nets = m_classes->item(at, 1) ? m_classes->item(at, 1)->text() : QString();
        for (const QString& pattern : nets.split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts)) {
            netClass.patterns.push_back(pattern.toStdString());
        }
        netClass.clearance = lengthIn(m_classes, at, 2);
        netClass.trackWidth = lengthIn(m_classes, at, 3);
        netClass.viaDiameter = lengthIn(m_classes, at, 4);
        netClass.viaDrill = lengthIn(m_classes, at, 5);
        {
            bool fine = false;
            const double ohms = m_classes->item(at, 6) ? m_classes->item(at, 6)->text().trimmed().replace(',', '.').toDouble(&fine) : 0;
            netClass.impedance = fine && ohms > 0 ? ohms : 0;
            const double pair = m_classes->item(at, 7) ? m_classes->item(at, 7)->text().trimmed().replace(',', '.').toDouble(&fine) : 0;
            netClass.diffImpedance = fine && pair > 0 ? pair : 0;
        }
        netClass.coplanarGap = lengthIn(m_classes, at, 8);
        netClass.pairWidth = lengthIn(m_classes, at, 9);
        netClass.pairGap = lengthIn(m_classes, at, 10);
        netClass.tuningProfile = m_classes->item(at, 11) ? m_classes->item(at, 11)->text().trimmed().toStdString() : std::string();
        if (netClass.name.empty()) {
            if (problem) *problem = tr("A class of nets needs a name.");
            continue;
        }
        const Coord diameter = netClass.viaDiameter > 0 ? netClass.viaDiameter : rules.viaDiameter;
        const Coord drill = netClass.viaDrill > 0 ? netClass.viaDrill : rules.viaDrill;
        if (problem && drill >= diameter) {
            *problem = tr("Class %1: the via drill must be smaller than the via diameter.").arg(QString::fromStdString(netClass.name));
        }
        rules.classes.push_back(netClass);
    }

    rules.pinPairs = m_pinPairs;
    const_cast<BoardSetup*>(this)->keepProfile();
    rules.tuningProfiles = m_profiles;
    rules.netChains = chains();
    if (problem) {
        for (const NetClass& netClass : rules.classes) {
            if (netClass.tuningProfile.empty() || std::any_of(m_profiles.begin(), m_profiles.end(), [&](const TuningProfile& one) { return one.name == netClass.tuningProfile; })) continue;
            *problem = tr("Class %1: there is no tuning profile %2.").arg(QString::fromStdString(netClass.name), QString::fromStdString(netClass.tuningProfile));
        }
    }
    rules.partClasses.clear();
    for (int row = 0; row < m_partClasses->rowCount(); ++row) {
        const auto of = [&](int column) { return m_partClasses->item(row, column) ? m_partClasses->item(row, column)->text().trimmed().toStdString() : std::string(); };
        const int side = static_cast<QComboBox*>(m_partClasses->cellWidget(row, 3))->currentIndex();
        const PartClass one{of(0), of(1), of(2), side == 1 ? "front" : side == 2 ? "back" : "", of(4), of(5), of(6), of(7)};
        if (one == PartClass{}) continue;
        if (const std::string wrong = partClassProblem(one); !wrong.empty() && problem) *problem = tr("Classes of parts, row %1: %2").arg(row + 1).arg(QString::fromStdString(wrong));
        rules.partClasses.push_back(one);
    }
    rules.sheetsAreClasses = m_sheetClasses->isChecked();
    rules.severity.clear();
    for (const ctrleda::drc::CheckType& known : ctrleda::drc::checkTypes()) {
        const QComboBox* weight = weightOf(QString::fromLatin1(known.type));
        const Severity chosen = static_cast<Severity>(weight ? weight->currentIndex() : static_cast<int>(known.severity));
        if (chosen != known.severity) {
            rules.severity[known.type] = chosen;
        }
    }
    for (const SchCheckType& known : schematicCheckTypes()) {
        const QComboBox* weight = weightOf(QString::fromLatin1(known.type));
        const Severity chosen = static_cast<Severity>(weight ? weight->currentIndex() : static_cast<int>(known.severity));
        if (chosen != known.severity) rules.severity[known.type] = chosen;
    }
    return rules;
}
