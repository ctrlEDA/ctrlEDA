// The way out to KiCad: a project written for it and read back with our importer is the same circuit on the same board.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>

#include <nlohmann/json.hpp>

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/SchCheck.h"
#include "ctrleda/core/SchEdit.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/KicadExport.h"
#include "ctrleda/io/KicadImport.h"

using namespace ctrleda;
using namespace ctrleda::core;
namespace fs = std::filesystem;

namespace {

// A folder of this very process: the tests run beside each other, each as a process of its own.
fs::path folderFor(const std::string& name) {
    static const std::string own = std::to_string(std::random_device{}());
    return fs::temp_directory_path() / ("ctrleda-kicad-" + name + "-" + own);
}

Board back(const Board& board, int version, std::map<std::string, std::string>* files = nullptr, std::vector<std::string>* notes = nullptr) {
    const fs::path folder = folderFor("export-" + std::to_string(version));
    fs::remove_all(folder);
    fs::create_directories(folder);
    const auto made = io::kicadProjectFiles(board, "there", version, notes);
    for (const auto& [name, text] : made) std::ofstream(folder / fs::path(name), std::ios::binary) << text;
    if (files) *files = made;
    Board read = io::importKicadProject((folder / "there.kicad_pro").string());
    fs::remove_all(folder);
    return read;
}

Point moved(Point p, Point by) { return {p.x + by.x, p.y + by.y}; }

using Pins = std::set<std::string>;
// What is joined to what in the schematic, whatever it is called.
std::multiset<Pins> joined(const Schematic& schematic) {
    std::multiset<Pins> nets;
    for (const io::NetlistNet& net : io::schematicNetlist(schematic).nets) {
        Pins pins;
        for (const auto& [reference, pin] : net.pins) pins.insert(reference + "." + pin);
        if (pins.size() > 1) nets.insert(pins);
    }
    return nets;
}
std::multiset<Pins> joinedPads(const Board& board) {
    std::map<int, Pins> nets;
    for (const Footprint& part : board.footprints) for (const Pad& pad : part.pads) if (pad.net > 0) nets[pad.net].insert(part.reference + "." + pad.name);
    std::multiset<Pins> all;
    for (const auto& [net, pins] : nets) all.insert(pins);
    return all;
}
Point corner(const Board& board) {
    Coord x = board.outline.empty() ? 0 : board.outline[0].x, y = board.outline.empty() ? 0 : board.outline[0].y;
    for (Point p : board.outline) x = std::min(x, p.x), y = std::max(y, p.y);
    return {x, y};
}
// Pads by their place from the upper left corner of the board, in tenths of a micrometre.
std::multiset<std::string> pads(const Board& board) {
    const Point from = corner(board);
    const auto near = [](Coord value) { return std::to_string((value + (value >= 0 ? 500 : -500)) / 1000); };
    std::multiset<std::string> all;
    for (const Footprint& part : board.footprints) {
        for (const Pad& pad : part.pads) {
            const Point at = padPosition(part, pad);
            all.insert(part.reference + "." + pad.name + " " + near(at.x - from.x) + " " + near(at.y - from.y) + " " + near(pad.width) + "x" + near(pad.height) + " " + near(pad.drill) + (part.side == Side::Back ? " back" : ""));
        }
    }
    return all;
}

template <class T>
std::string differ(const std::multiset<T>& a, const std::multiset<T>& b) {
    std::string made;
    const auto text = [](const auto& of) { if constexpr (std::is_same_v<std::decay_t<decltype(of)>, std::string>) return of; else { std::string all; for (const auto& s : of) all += s + " "; return all; } };
    int count = 0;
    for (const T& one : a) if (!b.count(one) && ++count < 8) made += "\ngone: " + text(one);
    count = 0;
    for (const T& one : b) if (!a.count(one) && ++count < 8) made += "\nnew: " + text(one);
    return made;
}

}  // namespace

TEST_CASE("The example boards come back from KiCad's files as they were", "[kicad-export][slow]") {
    const fs::path examples = fs::path(CTRLEDA_TEST_DATA) / ".." / ".." / "examples";
    std::vector<fs::path> boards;
    if (fs::exists(examples)) for (const auto& entry : fs::recursive_directory_iterator(examples)) if (entry.path().extension() == ".ctrlboard") boards.push_back(entry.path());
    if (boards.empty()) SKIP("The examples are not here");
    std::sort(boards.begin(), boards.end());
    for (const fs::path& path : boards) {
        const Board board = io::loadBoard(path.string());
        for (const int version : {6, 9}) {
            INFO(path.filename().string() << " for KiCad " << version);
            std::vector<std::string> notes;
            const Board there = back(board, version, nullptr, &notes);
            INFO(differ(joined(board.schematic), joined(there.schematic)));
            CHECK((joined(there.schematic) == joined(board.schematic)));
            INFO(differ(joinedPads(board), joinedPads(there)));
            CHECK((joinedPads(there) == joinedPads(board)));
            INFO(differ(pads(board), pads(there)));
            CHECK((pads(there) == pads(board)));
            CHECK(there.vias.size() == board.vias.size());
            CHECK(there.copperLayers == board.copperLayers);
        }
    }
}

namespace {

// A schematic with one of everything, on three sheets of which one is drawn twice.
Schematic everything() {
    const auto symbols = builtinSymbols();
    Schematic top;
    top.sheet.title = "Everything \"here\"", top.sheet.author = "P. K.", top.sheet.comments[1] = "second";
    const auto put = [&](Schematic& sheet, const std::string& kind, const std::string& reference, Point at, int rotation = 0, bool mirror = false, const std::string& value = {}) -> SchSymbol& {
        SchSymbol part = makeSchSymbol(sheet, symbols.at(kind));
        part.reference = reference, part.position = at, part.rotation = rotation, part.mirror = mirror;
        if (!value.empty()) part.value = value;
        part.footprint = "R_0603";
        sheet.symbols.push_back(part);
        return sheet.symbols.back();
    };
    const auto g = [](int x, int y) { return Point{x * kSchematicGrid, y * kSchematicGrid}; };
    // Every way a part can lie, each pin with a name of its own.
    int n = 0;
    for (const bool mirror : {false, true}) for (const int rotation : {0, 90, 180, 270}) {
        ++n;
        SchSymbol& d = put(top, "D", "D" + std::to_string(n), g(10 * n, 40), rotation, mirror);
        for (const SymbolPin& pin : d.symbol.pins) top.labels.push_back({"D" + pin.number + (n % 2 ? "A" : "B"), pinPosition(d, pin)});
    }
    top.symbols[2].doNotPlace = true;
    top.symbols[3].fields["mpn"] = "1N4148";
    top.symbols[4].referenceShift = {1'270'000, 2'540'000}, top.symbols[4].referenceUpright = true, top.symbols[4].valueSize = 2'000'000;
    // Wires that cross, that meet, and a pin on the middle of one.
    top.wires = {{g(10, 20), g(20, 20)}, {g(15, 25), g(15, 15)}, {g(40, 20), g(50, 20)}, {g(45, 20), g(45, 15)}, {g(60, 20), g(70, 20), true}, {g(62, 20), g(62, 10)}, {g(64, 20), g(65, 19)}};
    top.labels.insert(top.labels.end(), {{"X/1", g(10, 20)}, {"UP", g(15, 25), true}, {"T", g(40, 20)}, {"B[0..3]", g(70, 20)}, {"B0", g(62, 10)}, {"B1", g(65, 19)}});
    put(top, "R", "R1", g(10, 16), 90), put(top, "R", "R2", g(45, 10), 90), put(top, "R", "R3", g(62, 6), 90);
    // Supplies, and a plain name spelled as one.
    put(top, "GND", "#PWR1", g(80, 20)), put(top, "PWR", "#PWR2", g(84, 20), 0, false, "+3V3");
    SchSymbol& r4 = put(top, "R", "R4", g(82, 30), 90);
    top.labels.push_back({"GND", pinPosition(r4, r4.symbol.pins[0])}), top.labels.push_back({"+3V3", pinPosition(r4, r4.symbol.pins[1])});
    SchSymbol& r5 = put(top, "R", "R5", g(86, 30), 90);
    top.labels.push_back({"top/GND", pinPosition(r5, r5.symbol.pins[0])}), top.labels.push_back({"UP", pinPosition(r5, r5.symbol.pins[1]), true});
    // One pin for several pads, and pads of other names.
    SchSymbol& u1 = put(top, "R", "U1", g(90, 30), 90);
    u1.symbol.name = "SPECIAL", u1.symbol.pins[0].number = "[1,3-5]";
    top.labels.push_back({"MANY", pinPosition(u1, u1.symbol.pins[0])});
    // Notes, drawings, a table, a picture.
    top.texts = {{"one\ntwo", g(10, 5)}, {"upright", g(12, 5), 1'800'000, 90, true, true}, {"HV", g(12, 20), 1'270'000, 0, false, true, true}};
    top.drawings.push_back({SymbolGraphic::Kind::Rect, g(1, 1), g(4, 4), 0, false});
    top.drawings.push_back({SymbolGraphic::Kind::Circle, g(6, 2), {}, 2'000'000, true});
    top.drawings.push_back({SymbolGraphic::Kind::Arc, g(8, 2), g(10, 2), 1'000'000, false});
    top.drawings.back().stroke = SymbolGraphic::Stroke::Dotted, top.drawings.back().colour = "#ff8000", top.drawings.back().width = 300'000;
    SchTable table;
    table.at = g(20, 8), table.resize(3, 2);
    table.cells = {{"Rev", "What"}, {"A", "first"}, {"both", ""}}, table.merge(2, 0, 1, 2);
    top.tables.push_back(table);
    top.noConnects.push_back(g(100, 30));
    top.busAliases["CTRL"] = "EN PG";
    // Two boxes with one drawing, whose names go out by plain and by hierarchical names.
    Schematic inner;
    const auto fill = [&](Schematic& sheet, int from) {
        SchSymbol& a = put(sheet, "R", "R" + std::to_string(from), g(10, 10), 90);
        SchSymbol& b = put(sheet, "C", "C" + std::to_string(from), g(20, 10), 0);
        const std::vector<SymbolPin> pa = a.symbol.pins;
        sheet.labels = {{"IN", pinPosition(sheet.symbols[0], sheet.symbols[0].symbol.pins[0])}, {"OUT", pinPosition(sheet.symbols[0], sheet.symbols[0].symbol.pins[1])}, {"OUT", pinPosition(b, b.symbol.pins[0])}, {"GND", pinPosition(b, b.symbol.pins[1])}};
        sheet.labels[1].hierarchical = sheet.labels[2].hierarchical = true;
        sheet.labels[1].shape = sheet.labels[2].shape = LabelShape::Output;
    };
    SchSheetBox box;
    box.name = "amp one", box.position = g(100, 10), box.width = 10 * kSchematicGrid, box.height = 6 * kSchematicGrid;
    box.pins = {{"IN", g(100, 12), LabelShape::Input}, {"OUT", g(110, 12), LabelShape::Output}};
    top.addSheet(box);
    fill(top.children[0], 11);
    box.name = "amp two", box.copyOf = "amp one", box.position = g(120, 10);
    box.pins = {{"IN", g(120, 12), LabelShape::Input}, {"OUT", g(130, 12), LabelShape::Output}};
    top.addSheet(box);
    fill(top.children[1], 21);
    top.wires.push_back({g(110, 12), g(120, 12)});   // the one into the other
    top.labels.push_back({"T", g(100, 12)}), top.labels.push_back({"UP", g(130, 12), true});
    return top;
}

std::map<std::string, Pins> byName(const Schematic& schematic) {
    std::map<std::string, Pins> nets;
    for (const io::NetlistNet& net : io::schematicNetlist(schematic).nets) for (const auto& [reference, pin] : net.pins) nets[net.name].insert(reference + "." + pin);
    return nets;
}

}  // namespace

TEST_CASE("A drawing used on different sheets is one file of KiCad and comes back as one drawing", "[kicad-export]") {
    Board board;
    board.name = "shared";
    const auto g = [](int x, int y) { return Point{x * kSchematicGrid, y * kSchematicGrid}; };
    SchSheetBox box;
    box.width = 10 * kSchematicGrid, box.height = 6 * kSchematicGrid;
    box.name = "power", box.position = g(10, 10);
    board.schematic.addSheet(box);
    box.name = "audio", box.position = g(40, 10);
    board.schematic.addSheet(box);
    box.name = "filter", box.position = g(10, 10);
    board.schematic.children[0].addSheet(box);
    SchSymbol resistor = makeSchSymbol(board.schematic, builtinSymbols().at("R"));
    resistor.position = g(10, 10), resistor.footprint = "R_0603";
    board.schematic.children[0].children[0].symbols.push_back(resistor);
    box.name = "input", box.position = g(20, 10);
    board.schematic.children[1].addSheet(box);
    REQUIRE(shareDrawing(board.schematic, {0, 0}, {1, 0}));
    for (const int version : io::kicadVersions()) {
        INFO("for KiCad " << version);
        std::map<std::string, std::string> files;
        std::vector<std::string> notes;
        Board there = back(board, version, &files, &notes);
        CHECK(files.size() == 6);   // board, project, top, power, audio, filter
        REQUIRE(there.schematic.children.size() == 2);
        CHECK(there.schematic.children[0].boxes[0].drawing == "filter");
        CHECK(there.schematic.children[1].boxes[0].drawing == "filter");
        CHECK(there.schematic.boxes[0].drawing.empty());
        CHECK(there.schematic.children[1].children[0].symbols[0].reference == "R2");
        there.schematic.children[1].children[0].symbols[0].value = "47k";
        repeatSheets(there.schematic, {1, 0});
        CHECK(there.schematic.children[0].children[0].symbols[0].value == "47k");
        CHECK(there.schematic.children[0].children[0].symbols[0].reference == "R1");
    }
}

TEST_CASE("Everything a schematic can hold goes to KiCad and comes back", "[kicad-export]") {
    Board board;
    board.name = "all";
    board.schematic = everything();
    board.outline = {{0, 0}, {50'000'000, 0}, {50'000'000, 40'000'000}, {0, 40'000'000}};
    for (const int version : io::kicadVersions()) {
        INFO("for KiCad " << version);
        std::map<std::string, std::string> files;
        std::vector<std::string> notes;
        const Board there = back(board, version, &files, &notes);
        CHECK(files.size() == 4);   // board, project, two sheets
        CHECK(files.count("amp_one.kicad_sch") == 1);
        INFO(differ(joined(board.schematic), joined(there.schematic)));
        CHECK((joined(there.schematic) == joined(board.schematic)));
        CHECK((byName(there.schematic)["X/1"] == byName(board.schematic)["X/1"]));
        CHECK(byName(there.schematic).count("top/GND") == 1);
        CHECK(there.schematic.sheet.title == "Everything \"here\"");
        CHECK(there.schematic.sheet.comments[1] == "second");
        CHECK(there.schematic.sheet.comments[0] == "Author: P. K.");
        REQUIRE(there.schematic.boxes.size() == 2);
        CHECK(there.schematic.boxes[1].copyOf == "amp one");
        REQUIRE(there.schematic.boxes[0].pins.size() == 2);
        CHECK(there.schematic.boxes[0].pins[0].shape == LabelShape::Input);
        CHECK(there.schematic.boxes[0].pins[1].name == "OUT");
        // The parts lie as they lay: pins, texts.
        const Coord dx = there.schematic.symbols[0].position.x - board.schematic.symbols[0].position.x, dy = there.schematic.symbols[0].position.y - board.schematic.symbols[0].position.y;
        CHECK(dx % 1'270'000 == 0);
        REQUIRE(there.schematic.symbols.size() == board.schematic.symbols.size());
        for (std::size_t i = 0; i < board.schematic.symbols.size(); ++i) {
            const SchSymbol &a = board.schematic.symbols[i], &b = there.schematic.symbols[i];
            INFO(a.reference);
            CHECK(a.reference == b.reference);
            CHECK(a.value == b.value);
            CHECK(a.symbol.graphics.size() == b.symbol.graphics.size());
            for (std::size_t p = 0; p < a.symbol.pins.size() && a.reference != "U1"; ++p) CHECK((moved(pinPosition(a, a.symbol.pins[p]), {dx, dy}) == pinPosition(b, b.symbol.pins[p])));
            if (a.reference == "U1") continue;   // four pins of one: drawn as a box here
            const SymbolTexts was = symbolTexts(a), is = symbolTexts(b);
            CHECK(std::abs(was.reference.x + dx - is.reference.x) < 1'000);
            CHECK(std::abs(was.value.y + dy - is.value.y) < 1'000);
            CHECK(a.referenceUpright == b.referenceUpright);
        }
        CHECK(there.schematic.symbols[2].doNotPlace == (version >= 7));
        CHECK(there.schematic.symbols[3].fields.at("mpn") == "1N4148");
        CHECK(there.schematic.symbols[4].valueSize == 2'000'000);
        CHECK(there.schematic.busAliases.at("CTRL") == "EN PG");
        CHECK(there.schematic.noConnects.size() == 1);
        CHECK(there.schematic.tables.size() == (version >= 9 ? 1u : 0u));
        if (version >= 9) {
            CHECK(there.schematic.tables[0].cells == board.schematic.tables[0].cells);
            CHECK(there.schematic.tables[0].merged == board.schematic.tables[0].merged);
        }
        const auto note = std::find_if(there.schematic.texts.begin(), there.schematic.texts.end(), [](const SchText& t) { return t.text == "one\ntwo"; });
        REQUIRE(note != there.schematic.texts.end());
        CHECK(std::abs(note->at.y - dy - board.schematic.texts[0].at.y) < 1'000);
        CHECK(note->size == 1'800'000);
        CHECK(std::count_if(there.schematic.texts.begin(), there.schematic.texts.end(), [](const SchText& t) { return t.directive && t.text == "HV"; }) == (version >= 7 ? 1 : 0));
        if (version >= 7) {
            const auto arc = std::find_if(there.schematic.drawings.begin(), there.schematic.drawings.end(), [](const SymbolGraphic& d) { return d.kind == SymbolGraphic::Kind::Arc; });
            REQUIRE(arc != there.schematic.drawings.end());
            CHECK(arc->stroke == SymbolGraphic::Stroke::Dotted);
            CHECK(arc->colour == "#ff8000");
            CHECK(std::abs(arc->radius - 1'000'000) < 1'000);
        }
        // Crossing without a dot stays crossing; written twice it is the same file.
        CHECK(files == io::kicadProjectFiles(board, "there", version));
    }
    CHECK_THROWS(io::kicadProjectFiles(board, "there", 5));
}

TEST_CASE("Everything a board can hold goes to KiCad and comes back", "[kicad-export]") {
    Board board;
    board.name = "all";
    board.copperLayers = 4;
    board.outline = {{0, 0}, {50'000'000, 0}, {50'000'000, 40'000'000}, {0, 40'000'000}};
    board.cutouts = {{{5'000'000, 5'000'000}, {8'000'000, 5'000'000}, {8'000'000, 8'000'000}}};
    const int gnd = board.addNet("GND"), sig = board.addNet("SIG");
    for (const Side side : {Side::Front, Side::Back}) {
        Footprint part;
        part.name = "MIX:1", part.reference = side == Side::Front ? "U1" : "U2", part.value = "x";
        part.position = {side == Side::Front ? 15'000'000 : 35'000'000, 20'000'000}, part.rotation = 30, part.side = side;
        Pad smd;
        smd.name = "1", smd.width = 1'000'000, smd.height = 600'000, smd.offset = {-2'000'000, 1'000'000}, smd.rotation = 20, smd.shape = PadShape::RoundRect, smd.cornerRatio = 0.2, smd.net = gnd, smd.pasteShrink = 50'000;
        Pad own = smd;
        own.name = "2", own.height = 700'000, own.offset = {2'000'000, 1'000'000}, own.shape = PadShape::Polygon, own.outline = {{-500'000, -300'000}, {500'000, -300'000}, {500'000, 100'000}, {-200'000, 400'000}}, own.net = sig, own.clearance = 300'000;
        Pad hole;
        hole.name = "3", hole.type = PadType::ThroughHole, hole.shape = PadShape::Oval, hole.width = 1'600'000, hole.height = 2'400'000, hole.drill = 800'000, hole.drillHeight = 1'600'000, hole.offset = {0, -2'000'000}, hole.net = gnd;
        hole.forms[kInnerForms] = {PadShape::Circle, 1'200'000, 1'200'000, 0.25, {}};
        hole.forms[kFarForm] = {PadShape::Rect, 2'000'000, 3'000'000, 0.25, {}};
        Pad bare;
        bare.type = PadType::Mechanical, bare.width = bare.height = bare.drill = 1'000'000, bare.offset = {4'000'000, 0};
        part.pads = {smd, own, hole, bare};
        FootprintGraphic line;
        line.a = {-3'000'000, -3'000'000}, line.b = {3'000'000, -3'000'000}, line.width = 120'000;
        FootprintGraphic bow = line;
        bow.kind = FootprintGraphic::Kind::Arc, bow.radius = 700'000;
        FootprintGraphic name;
        name.kind = FootprintGraphic::Kind::Text, name.text = "${REFERENCE}", name.a = {0, 4'000'000}, name.size = 1'000'000, name.width = 150'000;
        part.graphics = {line, bow, name};
        board.footprints.push_back(part);
    }
    Track straight;
    straight.a = {10'000'000, 30'000'000}, straight.b = {20'000'000, 30'000'000}, straight.width = 250'000, straight.net = sig, straight.locked = true;
    Track bent = straight;
    bent.a = straight.b, bent.b = {24'000'000, 34'000'000}, bent.bow = 800'000, bent.layer = 2, bent.locked = false;
    board.tracks = {straight, bent};
    Via via;
    via.position = {20'000'000, 30'000'000}, via.diameter = 600'000, via.drill = 300'000, via.net = sig;
    Via blind = via;
    blind.position = {30'000'000, 30'000'000}, blind.from = 0, blind.to = 1, blind.sizes = {};
    board.vias = {via, blind};
    Zone zone;
    zone.net = gnd, zone.layer = 1, zone.outline = {{1'000'000, 1'000'000}, {30'000'000, 1'000'000}, {30'000'000, 20'000'000}}, zone.padConnection = PadConnection::Thermal, zone.priority = 3, zone.name = "inner", zone.clearance = 400'000, zone.hatched = true, zone.hatchAngle = 45;
    Zone shape;
    shape.net = 0, shape.layer = 0, shape.outline = {{40'000'000, 5'000'000}, {45'000'000, 5'000'000}, {45'000'000, 9'000'000}}, shape.solid = true, shape.keepIslands = true;
    board.zones = {zone, shape};
    Keepout keepout;
    keepout.outline = {{40'000'000, 30'000'000}, {45'000'000, 30'000'000}, {45'000'000, 35'000'000}}, keepout.layer = -1;
    board.keepouts = {keepout};
    RuleArea area;
    area.name = "fine", area.outline = {{12'000'000, 15'000'000}, {18'000'000, 15'000'000}, {18'000'000, 25'000'000}}, area.clearance = 120'000;
    board.ruleAreas = {area};
    board.rules.clearance = 180'000, board.rules.severity["courtyard_overlap"] = Severity::Ignore, board.rules.severity["unconnected_pin"] = Severity::Warning;
    setPinPairWeight(board.rules.pinPairs, PinType::Input, PinType::Output, Severity::Error);
    NetClass power;
    power.name = "POWER", power.patterns = {"GND"}, power.trackWidth = 500'000;
    board.rules.classes = {power};
    board.rules.pairClearances = {{"GND", "@POWER", 700'000, {}}};

    // A part, a track, a via, a pour and a drawing in groups, one in the other.
    FootprintGraphic logo;
    logo.a = {2'000'000, 38'000'000}, logo.b = {6'000'000, 38'000'000}, logo.width = 200'000, logo.group = 1;
    board.drawings = {logo};
    board.footprints[0].group = 1, board.tracks[1].group = 2, board.vias[0].group = 2, board.zones[0].group = 2;
    board.groupParents[1] = 2;

    for (const int version : io::kicadVersions()) {
        INFO("for KiCad " << version);
        std::map<std::string, std::string> files;
        std::vector<std::string> notes;
        const Board there = back(board, version, &files, &notes);
        INFO(differ(pads(board), pads(there)));
        CHECK((pads(there) == pads(board)));
        CHECK((joinedPads(there) == joinedPads(board)));
        REQUIRE(there.footprints.size() == 2);
        CHECK(there.copperLayers == 4);
        CHECK(there.cutouts.size() == 1);
        const Point from = corner(board), to = corner(there), by{to.x - from.x, to.y - from.y};
        for (std::size_t f = 0; f < 2; ++f) {
            const Footprint &a = board.footprints[f], &b = there.footprints[f];
            INFO(a.reference);
            CHECK(a.side == b.side);
            REQUIRE(b.pads.size() == 4);
            CHECK(std::abs(b.pads[0].rotation - 20) < 0.001);
            CHECK(b.pads[0].shape == PadShape::RoundRect);
            CHECK(b.pads[0].pasteShrink == 50'000);
            REQUIRE(b.pads[1].outline.size() == 4);
            for (std::size_t i = 0; i < 4; ++i) CHECK(b.pads[1].outline[i] == a.pads[1].outline[i]);
            CHECK(b.pads[1].clearance == 300'000);
            CHECK(b.pads[2].drillHeight == 1'600'000);
            CHECK((b.pads[2].forms == (version >= 9 ? a.pads[2].forms : decltype(a.pads[2].forms){})));
            CHECK(b.pads[3].type == PadType::Mechanical);
            const auto bow = std::find_if(b.graphics.begin(), b.graphics.end(), [](const FootprintGraphic& d) { return d.kind == FootprintGraphic::Kind::Arc; });
            REQUIRE(bow != b.graphics.end());
            CHECK(std::abs(bow->radius - 700'000) < 1'000);
            CHECK(std::abs(bow->a.x - a.graphics[1].a.x) < 1'000);
            const auto name = std::find_if(b.graphics.begin(), b.graphics.end(), [](const FootprintGraphic& d) { return d.text == "${REFERENCE}"; });
            REQUIRE(name != b.graphics.end());
            CHECK(name->mirrored == false);
            CHECK(std::abs(name->a.y - 4'000'000) < 1'000);
        }
        REQUIRE(there.tracks.size() == 2);
        CHECK(there.tracks[0].locked);
        CHECK((there.tracks[1].a == moved(bent.a, by)));
        CHECK(std::abs(there.tracks[1].bow - 800'000) < 1'000);
        CHECK(there.tracks[1].layer == 2);
        const int outer = there.tracks[1].group, inner = there.footprints[0].group;
        CHECK(outer > 0);
        CHECK(inner > 0);
        CHECK(inner != outer);
        CHECK(there.groupParents.at(inner) == outer);
        REQUIRE(there.drawings.size() == 1);
        CHECK(there.drawings[0].group == inner);
        CHECK(there.vias[0].group == outer);
        CHECK(there.footprints[1].group == 0);
        REQUIRE(there.vias.size() == 2);
        CHECK(there.vias[1].to == 1);
        REQUIRE(there.zones.size() == 2);
        const Zone& poured = there.zones[0].solid ? there.zones[1] : there.zones[0];
        CHECK(poured.priority == 3);
        CHECK(poured.name == "inner");
        CHECK(poured.hatched);
        CHECK(poured.padConnection == PadConnection::Thermal);
        CHECK(poured.clearance == 400'000);
        CHECK(there.keepouts.size() == 1);
        CHECK(there.keepouts[0].layer == -1);
        CHECK(there.rules.clearance == 180'000);
        CHECK(there.rules.severity.at("courtyard_overlap") == Severity::Ignore);
        CHECK(there.rules.severity.at("unconnected_pin") == Severity::Warning);
        CHECK(there.rules.pinPairs == board.rules.pinPairs);
        REQUIRE(there.rules.classes.size() == 1);
        CHECK(there.rules.classes[0].trackWidth == 500'000);
        CHECK(there.clearanceBetween(there.findNet("GND"), there.findNet("SIG")) >= 180'000);
        CHECK(files.at("there.kicad_dru").find("0.7mm") != std::string::npos);
        // The project file is JSON.
        CHECK(nlohmann::json::parse(files.at("there.kicad_pro"))["meta"]["version"] == 1);
    }
}

TEST_CASE("A project for KiCad is not written over files that are there", "[kicad-export]") {
    const fs::path folder = folderFor("there");
    fs::remove_all(folder);
    Board board;
    board.name = "x";
    const std::string path = (folder / "x.kicad_pro").string();
    CHECK(io::writeKicadProject(board, path, 9).size() == 3);
    CHECK(io::kicadFilesThere(board, path, 9).size() == 3);
    CHECK_THROWS(io::writeKicadProject(board, path, 9));
    CHECK(io::writeKicadProject(board, path, 9, true).size() == 3);
    fs::remove_all(folder);
}
