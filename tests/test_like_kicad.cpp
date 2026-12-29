// What the nets and the two checks make of a design, where KiCad has a plain answer: the same is asked of ctrlEDA here.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "ctrleda/core/BoardShape.h"
#include "ctrleda/core/Copper.h"
#include "ctrleda/core/CustomRules.h"
#include "ctrleda/core/SchCheck.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/KicadImport.h"
#include "helpers.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

Point mm(double x, double y) { return {fromMm(x), fromMm(y)}; }

SymbolDef onePin(PinType type = PinType::Passive) {
    SymbolDef symbol;
    symbol.name = "TP", symbol.prefix = "TP", symbol.footprint = "TP";
    symbol.pins.push_back({"1", "P", {0, 0}, 0, kSchematicGrid, false, type, 0});
    return symbol;
}

void place(Schematic& sheet, const std::string& reference, Point at, PinType type = PinType::Passive) {
    SchSymbol symbol = makeSchSymbol(sheet, onePin(type));
    symbol.reference = reference;
    symbol.position = at;
    sheet.symbols.push_back(symbol);
}

void supply(Schematic& sheet, const std::string& net, Point at, bool local = false) {
    SchSymbol symbol = makeSchSymbol(sheet, builtinSymbols().at("PWR"));
    symbol.symbol.localPower = local;
    symbol.value = net;
    symbol.position = at;
    sheet.symbols.push_back(symbol);
}

std::string netOf(const SchConnectivity& nets, const std::string& reference, const std::string& pin = "1") {
    for (const SchNet& net : nets.nets) {
        if (std::find(net.pins.begin(), net.pins.end(), std::pair{reference, pin}) != net.pins.end()) return net.name;
    }
    return {};
}

long count(const std::vector<SchProblem>& all, const std::string& type) {
    return std::count_if(all.begin(), all.end(), [&](const SchProblem& p) { return p.type == type; });
}

std::vector<SchProblem> checked(const Schematic& sheet) {
    Board board;
    board.schematic = sheet;
    return checkSchematicOf(board, {});
}

long count(const drc::Report& report, const std::string& type) {
    return std::count_if(report.violations.begin(), report.violations.end(), [&](const drc::Violation& v) { return v.type == type; });
}

Board square(double side) {
    Board board;
    board.outline = {{0, 0}, mm(side, 0), mm(side, side), mm(0, side)};
    return board;
}

void track(Board& board, int net, double y, double width) {
    Track track;
    track.net = net, track.a = mm(5, y), track.b = mm(15, y), track.width = fromMm(width);
    board.tracks.push_back(track);
}

// A folder for the files of one test, taken away again at its end.
struct Folder {
    std::filesystem::path path;
    explicit Folder(const std::string& name) : path(std::filesystem::temp_directory_path() / ("ctrleda-" + name)) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~Folder() { std::filesystem::remove_all(path); }
    std::string write(const std::string& name, const std::string& text) const {
        std::ofstream(path / name) << text;
        return (path / name).string();
    }
};

const std::string kPart = R"((symbol "T:TP" (property "Reference" "TP" (at 0 0 0)) (property "Value" "TP" (at 0 0 0))
    (symbol "TP_1_1" (pin passive line (at 0 0 0) (length 2.54) (name "P") (number "1")))))";

std::string part(const std::string& reference, double x, double y, const std::string& uuid, const std::string& more = "") {
    return "(symbol (lib_id \"T:TP\") (at " + std::to_string(x) + " " + std::to_string(y) + " 0) (unit 1) (uuid " + uuid + ") (property \"Reference\" \"" + reference +
           "\" (at 0 0 0)) (property \"Value\" \"TP\" (at 0 0 0)) " + more + ")\n";
}

}  // namespace

TEST_CASE("Two entries that leave a bus at one point stay two nets", "[schematic][kicad]") {
    Schematic sheet;
    sheet.wires.push_back({mm(0, 0), mm(0, 25.4), true});
    sheet.wires.push_back({mm(0, 12.7), mm(2.54, 10.16)});
    sheet.wires.push_back({mm(0, 12.7), mm(-2.54, 10.16)});
    sheet.wires.push_back({mm(2.54, 10.16), mm(12.7, 10.16)});
    sheet.wires.push_back({mm(-2.54, 10.16), mm(-12.7, 10.16)});
    sheet.labels.push_back({"D[0..1]", mm(0, 25.4)});
    sheet.labels.push_back({"D0", mm(5.08, 10.16)});
    sheet.labels.push_back({"D1", mm(-5.08, 10.16)});
    place(sheet, "TP1", mm(12.7, 10.16)), place(sheet, "TP2", mm(-12.7, 10.16));
    const SchConnectivity nets = findSchematicNets(sheet);
    CHECK(netOf(nets, "TP1") == "D0");
    CHECK(netOf(nets, "TP2") == "D1");
    CHECK(count(nets.problems, "bus_member") == 0);
}

TEST_CASE("A bus goes into a sheet under another name, net by net, and a global bus joins sheets", "[schematic][kicad]") {
    Schematic root;
    SchSheetBox box;
    box.name = "in";
    box.position = mm(50.8, 0), box.width = fromMm(25.4), box.height = fromMm(25.4);
    box.pins.push_back({"D[0..1]", mm(50.8, 12.7)});
    root.addSheet(box);
    root.wires.push_back({mm(25.4, 12.7), mm(50.8, 12.7), true});
    root.labels.push_back({"DATA[1..0]", mm(25.4, 12.7)});
    for (int i = 0; i < 2; ++i) {
        const double x = -12.7 * i;
        root.labels.push_back({"DATA" + std::to_string(i), mm(x, 0)});
        place(root, "TP" + std::to_string(i + 1), mm(x, 0));
        Schematic& child = root.children[0];
        child.labels.push_back({"D" + std::to_string(i), mm(x, 0)});
        place(child, "TP" + std::to_string(i + 11), mm(x, 0));
        for (Schematic* sheet : {&root, &child}) {
            sheet->labels.push_back({"G" + std::to_string(i), mm(x, -25.4)});
            place(*sheet, "TP" + std::to_string(i + (sheet == &root ? 21 : 31)), mm(x, -25.4));
        }
    }
    SchLabel inside{"D[0..1]", mm(0, 50.8)};
    inside.hierarchical = true;
    root.children[0].labels.push_back(inside);
    for (Schematic* sheet : {&root, &root.children[0]}) {
        sheet->wires.push_back({mm(0, 76.2), mm(12.7, 76.2), true});
        sheet->labels.push_back({"G[0..1]", mm(0, 76.2), true});
    }
    const SchConnectivity nets = findSchematicNets(root);
    // [1..0] is the same row as [0..1]: DATA0 goes to D0. The name on the uppermost sheet names the net.
    CHECK(netOf(nets, "TP1") == "DATA0");
    CHECK(netOf(nets, "TP11") == "DATA0");
    CHECK(netOf(nets, "TP12") == "DATA1");
    CHECK(netOf(nets, "TP21") == "G0");
    CHECK(netOf(nets, "TP31") == "G0");
    CHECK(netOf(nets, "TP32") == "G1");
}

TEST_CASE("A mark for an open pin quiets its net, and is told where the net joins pins after all", "[schematic][kicad]") {
    Schematic sheet;
    place(sheet, "TP1", mm(0, 0), PinType::Input);
    sheet.wires.push_back({mm(0, 0), mm(12.7, 0)});
    sheet.noConnects.push_back(mm(12.7, 0));
    CHECK(checked(sheet).empty());
    sheet.labels.push_back({"A", mm(5.08, 0)});
    CHECK(count(checked(sheet), "label_one_pin") == 0);
    // The other pin is joined by the name, far from the mark.
    sheet.labels.push_back({"A", mm(0, 25.4)});
    place(sheet, "TP2", mm(0, 25.4));
    CHECK(count(checked(sheet), "no_connect_connected") == 1);
}

TEST_CASE("Net names without a pin, supply symbols on nothing and stacked pins left open are told", "[schematic][kicad]") {
    Schematic sheet;
    sheet.wires.push_back({mm(0, 0), mm(12.7, 0)});
    sheet.labels.push_back({"NOWHERE", mm(0, 0)});
    supply(sheet, "+5V", mm(25.4, 0));
    SymbolDef twice = onePin();
    twice.pins.push_back(twice.pins[0]);
    twice.pins[1].number = "2";
    SchSymbol stacked = makeSchSymbol(sheet, twice);
    stacked.reference = "U1", stacked.position = mm(0, 25.4);
    sheet.symbols.push_back(stacked);
    const std::vector<SchProblem> all = checked(sheet);
    CHECK(count(all, "loose_label") == 1);
    CHECK(count(all, "unconnected_pin") == 2);
}

TEST_CASE("A supply of its own sheet does not meet the supply of that name elsewhere", "[schematic][kicad]") {
    Schematic root;
    SchSheetBox box;
    box.name = "a";
    root.addSheet(box);
    supply(root, "REF", mm(0, 0)), place(root, "TP1", mm(0, 0));
    supply(root.children[0], "REF", mm(0, 0), true), place(root.children[0], "TP2", mm(0, 0));
    supply(root, "REF", mm(25.4, 0), true), place(root, "TP3", mm(25.4, 0));
    const SchConnectivity nets = findSchematicNets(root);
    CHECK(netOf(nets, "TP1") == "REF");
    CHECK(netOf(nets, "TP2") == "a/REF");
    CHECK(netOf(nets, "TP3") == "top/REF");
    CHECK(count(nets.problems, "label_local_global") == 2);
    Board board;
    board.schematic = root;
    CHECK(io::readBoard(io::writeBoard(board)).schematic.children[0].symbols[0].symbol.localPower);
}

TEST_CASE("Names written almost the same: capital letters, a plus, 5K5 for 5.5K", "[schematic][kicad]") {
    Schematic sheet;
    double x = 0;
    for (const char* name : {"Enable", "ENABLE", "+6V", " 6V", "5K5V", "5.5KV", "-4V", "4V"}) sheet.labels.push_back({name, mm(x += 12.7, 0)});
    CHECK(count(checked(sheet), "similar_names") == 3);
}

TEST_CASE("Ground pins are looked at by the kind of the pin and by every name of the ground", "[schematic][kicad]") {
    SymbolDef chip = onePin(PinType::PowerIn);
    chip.name = "CHIP";
    chip.pins[0].name = "GND";
    chip.pins.push_back({"2", "VSS", mm(12.7, 0), 0, kSchematicGrid, false, PinType::PowerIn, 0});
    Schematic sheet;
    SchSymbol symbol = makeSchSymbol(sheet, chip);
    symbol.reference = "U1";
    sheet.symbols.push_back(symbol);
    supply(sheet, "GND", mm(0, 0));
    supply(sheet, "Earth", mm(12.7, 0));
    CHECK(count(checked(sheet), "ground_pin") == 0);
    sheet.symbols.back().value = "+5V";
    CHECK(count(checked(sheet), "ground_pin") == 1);
}

TEST_CASE("Pins and pads a part joins inside itself are one net and ask for no track", "[schematic][kicad]") {
    SymbolDef button = onePin();
    button.name = "SW";
    for (int i = 2; i <= 4; ++i) button.pins.push_back({std::to_string(i), "", mm(12.7 * i, 0), 0, kSchematicGrid, false, PinType::Passive, 0});
    button.jumpers = {{"1", "3"}, {"2", "4"}};
    Schematic sheet;
    SchSymbol symbol = makeSchSymbol(sheet, button);
    symbol.reference = "SW1";
    sheet.symbols.push_back(symbol);
    const SchConnectivity nets = findSchematicNets(sheet);
    CHECK(netOf(nets, "SW1", "1") == netOf(nets, "SW1", "3"));
    CHECK(netOf(nets, "SW1", "1") != netOf(nets, "SW1", "2"));

    Board board = square(20);
    const int net = board.addNet("A");
    Footprint part = test::chip("SW1", 10, 10);
    for (Pad& pad : part.pads) pad.net = net;
    board.footprints.push_back(part);
    CHECK(findAirwires(board).size() == 1);
    board.footprints[0].jumpers = {{"1", "2"}};
    CHECK(findAirwires(board).empty());
    const Board again = io::readBoard(io::writeBoard(board));
    CHECK(again.footprints[0].jumpers == board.footprints[0].jumpers);
}

TEST_CASE("KiCad 6 keeps the references of a sheet used twice at the end of the top sheet", "[io][kicad]") {
    const Folder folder("kicad-instances");
    const auto box = [](const std::string& name, const std::string& uuid, double y) {
        return "(sheet (at 50 " + std::to_string(y) + ") (size 20 10) (uuid " + uuid + ") (property \"Sheet name\" \"" + name +
               "\" (at 0 0 0)) (property \"Sheet file\" \"in.kicad_sch\" (at 0 0 0)) (property \"REF\" \"V_" + name + "\" (at 0 0 0)))\n";
    };
    folder.write("in.kicad_sch", "(kicad_sch (version 20211123) (uuid cc) (lib_symbols " + kPart + ")\n" + part("TP?", 10, 10, "p1") +
                                     "(label \"${REF}\" (at 10 10 0)) (label \"plain\" (at 30 10 0)))");
    const std::string top = folder.write("top.kicad_sch", "(kicad_sch (version 20211123) (uuid aa) (lib_symbols " + kPart + ")\n" + box("one", "s1", 0) + box("two", "s2", 50) +
        "(symbol_instances (path \"/s1/p1\" (reference \"TP1\") (unit 1) (value \"red\") (footprint \"\")) (path \"/s2/p1\" (reference \"TP2\") (unit 1) (value \"blue\") (footprint \"\"))))");
    const Schematic schematic = io::importKicadSchematic(top);
    REQUIRE(schematic.children.size() == 2);
    CHECK(schematic.children[0].symbols.at(0).reference == "TP1");
    CHECK(schematic.children[1].symbols.at(0).reference == "TP2");
    CHECK(schematic.children[1].symbols.at(0).value == "blue");
    // A name made of a field of the box: each use has its own, so they are not one drawing.
    CHECK(schematic.children[0].labels.at(0).net == "V_one");
    CHECK(schematic.children[1].labels.at(0).net == "V_two");
    CHECK(schematic.boxes[1].copyOf.empty());
}

TEST_CASE("A KiCad project with several sheets at the top comes over whole", "[io][kicad]") {
    const Folder folder("kicad-tops");
    const auto page = [](const std::string& uuid, const std::string& reference, const std::string& id) {
        return "(kicad_sch (version 20250114) (uuid " + uuid + ") (lib_symbols " + kPart + ")\n" + part(reference, 10, 10, id) +
               "(label \"OUT\" (at 10 10 0)) (global_label \"${SHEETNAME}_ALL\" (at 30 10 0)))";
    };
    folder.write("first page.kicad_sch", page("aa", "TP1", "p1"));
    folder.write("second.kicad_sch", page("bb", "TP2", "p2"));
    const std::string project = folder.write("both.kicad_pro", R"({"schematic": {"top_level_sheets": [
        {"filename": "first page.kicad_sch", "name": "Page1", "uuid": "aa"}, {"filename": "second.kicad_sch", "name": "Page2", "uuid": "s2"},
        {"filename": "gone.kicad_sch", "name": "Page3", "uuid": "cc"}]}})");
    io::KicadProjectReport report;
    const Board board = io::importKicadProject(project, &report);
    REQUIRE(board.schematic.boxes.size() == 2);
    CHECK(board.schematic.boxes[0].name == "Page1");
    CHECK(board.schematic.boxes[1].drawing.empty());
    CHECK(board.schematic.children[1].symbols.at(0).reference == "TP2");
    CHECK(board.schematic.children[1].labels.at(1).net == "Page2_ALL");
    const SchConnectivity nets = findSchematicNets(board.schematic);
    CHECK(netOf(nets, "TP1") == "Page1/OUT");   // the same plain name on two sheets: two nets, as in KiCad
    CHECK(netOf(nets, "TP2") == "Page2/OUT");
    CHECK(std::any_of(report.notes.begin(), report.notes.end(), [](const std::string& note) { return note.find("gone.kicad_sch") != std::string::npos; }));

    // One sheet called otherwise than the project; a list whose files are not there is passed over.
    const std::string other = folder.write("other.kicad_pro", R"({"schematic": {"top_level_sheets": [{"filename": "second.kicad_sch", "name": "Root", "uuid": "bb"}]}})");
    CHECK(io::importKicadProject(other).schematic.symbols.at(0).reference == "TP2");
    folder.write("old.kicad_sch", page("dd", "TP4", "p4"));
    const std::string stale = folder.write("old.kicad_pro", R"({"schematic": {"top_level_sheets": [{"filename": "template.kicad_sch", "name": "Root", "uuid": "ee"}]}})");
    CHECK(io::importKicadProject(stale).schematic.symbols.at(0).reference == "TP4");
}

TEST_CASE("A plain name of KiCad's top sheet stays apart from the global name spelled the same", "[io][kicad]") {
    const Folder folder("kicad-local");
    const std::string top = folder.write("top.kicad_sch", "(kicad_sch (version 20231120) (uuid aa) (lib_symbols " + kPart + ")\n" + part("TP1", 10, 10, "p1") + part("TP2", 50, 10, "p2") +
                                                              "(label \"BUSY\" (at 10 10 0)) (global_label \"BUSY\" (at 50 10 0)))");
    const Schematic schematic = io::importKicadSchematic(top);
    const SchConnectivity nets = findSchematicNets(schematic);
    CHECK(netOf(nets, "TP1") == "top/BUSY");
    CHECK(netOf(nets, "TP2") == "BUSY");
    CHECK(count(nets.problems, "label_local_global") == 1);
}

TEST_CASE("A net tie lets the copper of a footprint join its pads; without one it is a short", "[drc][kicad]") {
    Board board = square(20);
    const int a = board.addNet("A"), b = board.addNet("B");
    Footprint tie = test::chip("NT1", 10, 10);
    tie.pads[0].net = a, tie.pads[1].net = b;
    Pad bridge = tie.pads[0];
    bridge.name.clear(), bridge.net = 0, bridge.offset = {0, 0}, bridge.width = fromMm(1.6), bridge.height = fromMm(0.3);
    tie.pads.push_back(bridge);
    board.footprints.push_back(tie);
    CHECK(count(drc::check(board), "short") == 1);
    board.footprints[0].netTies = {{"1", "2"}};
    CHECK(count(drc::check(board), "short") == 0);
    CHECK(netTiesText(board.footprints[0].netTies) == "1, 2");
    CHECK(io::readBoard(io::writeBoard(board)).footprints[0].netTies == board.footprints[0].netTies);
}

TEST_CASE("A pad has a clearance of its own, and a pair a gap of its own", "[drc][kicad]") {
    Board board = square(20);
    board.rules.clearance = fromMm(0.2);
    const int a = board.addNet("A"), b = board.addNet("B");
    board.footprints.push_back(test::testPoint("TP1", 10, 10, 1));
    board.footprints[0].pads[0].net = a;
    track(board, b, 11, 0.4);   // 0.3 mm from the pad
    CHECK(count(drc::check(board), "clearance") == 0);
    board.footprints[0].pads[0].clearance = fromMm(0.5);
    CHECK(count(drc::check(board), "clearance") == 1);
    board.footprints.clear(), board.tracks.clear();
    const int p = board.addNet("USB_P"), n = board.addNet("USB_N");
    board.rules.pairGap = fromMm(0.12);
    track(board, p, 10, 0.2);
    track(board, n, 10.32, 0.2);
    CHECK(count(drc::check(board), "clearance") == 0);
    board.tracks[1].net = b;
    CHECK(count(drc::check(board), "clearance") == 1);
}

TEST_CASE("Holes in the room of another part, a crossing outline and a text that calls itself an error", "[drc][kicad]") {
    Board board = square(30);
    board.footprints.push_back(test::chip("R1", 10, 10));
    FootprintGraphic yard;
    yard.kind = FootprintGraphic::Kind::Polygon, yard.layer = DrawLayer::Courtyard;
    yard.points = {mm(-3, -3), mm(3, -3), mm(3, 3), mm(-3, 3)};
    board.footprints[0].graphics.push_back(yard);
    board.footprints.push_back(test::testPoint("H1", 12, 12, 1));
    board.footprints[1].pads[0].type = PadType::ThroughHole;
    board.footprints[1].pads[0].drill = fromMm(0.6);
    CHECK(count(drc::check(board), "hole_in_courtyard") == 1);
    board.outline = {{0, 0}, mm(30, 30), mm(30, 0), mm(0, 30)};
    CHECK(count(drc::check(board), "outline_crossing") == 1);
    FootprintGraphic text;
    text.kind = FootprintGraphic::Kind::Text, text.text = "${DRC_ERROR look here}", text.a = mm(10, 2), text.size = fromMm(1);
    board.drawings.push_back(text);
    CHECK(count(drc::check(board), "note_error") == 1);
}

TEST_CASE("Rules KiCad has and ctrlEDA cannot read become remarks, the others work", "[io][kicad]") {
    const Folder folder("kicad-rules-left");
    folder.write("b.kicad_pcb", R"((kicad_pcb (version 20240108) (net 0 "") (net 1 "A") (gr_rect (start 0 0) (end 20 20) (layer "Edge.Cuts"))
      (gr_text_box "in a frame" (start 1 1) (end 9 4) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))) (border yes) (stroke (width 0.1) (type solid)))))");
    folder.write("b.kicad_pro", R"({"board": {"design_settings": {"rules": {"min_clearance": 0.1}}}})");
    folder.write("b.kicad_dru", "(version 1)\n(rule chains (condition \"A.ofTomorrow('x')\") (constraint clearance (min 1mm)))\n"
                                "(rule wide (condition \"A.NetName == 'A'\") (constraint track_width (min 0.5mm)))\n");
    io::KicadProjectReport report;
    Board board = io::importKicadProject((folder.path / "b.kicad_pro").string(), &report);
    CHECK(std::any_of(report.notes.begin(), report.notes.end(), [](const std::string& note) { return note.find("A custom rule was left out") != std::string::npos; }));
    track(board, board.addNet("A"), 5, 0.3);
    CHECK(count(drc::check(board), "rule_text") == 0);
    CHECK(count(drc::check(board), "track_width") == 1);
    // The text box is a text and a frame of four lines or one shape.
    CHECK(std::any_of(board.drawings.begin(), board.drawings.end(), [](const FootprintGraphic& g) { return g.text.find("in a frame") != std::string::npos; }));
    CHECK(board.drawings.size() >= 2);
}

TEST_CASE("The copper of a KiCad pad can stand beside its hole, and a pad of the back is written mirrored", "[io][kicad]") {
    Board board;
    io::importKicadBoard(R"((kicad_pcb (version 20240108) (net 0 "") (net 1 "A") (net 2 "B")
      (gr_rect (start 0 0) (end 40 40) (layer "Edge.Cuts"))
      (footprint "F" (layer "F.Cu") (at 10 20 90) (property "Reference" "U1" (at 0 0 0))
        (pad "1" smd rect (at 1 0 90) (size 2 1) (drill (offset 0.5 0)) (layers "F.Cu") (net 1 "A"))
        (pad "2" thru_hole rect (at 5 0 90) (size 3 1) (drill 0.6 (offset 0.75 0)) (layers "*.Cu") (net 2 "B")))
      (footprint "G" (layer "B.Cu") (at 30 20) (property "Reference" "U2" (at 0 0 0))
        (pad "1" smd custom (at 0 0) (size 0.2 0.2) (layers "B.Cu") (net 1 "A") (options (clearance outline) (anchor rect))
          (primitives (gr_poly (pts (xy 0 0) (xy 3 0) (xy 3 1) (xy 0 1)) (width 0) (fill yes))))))
      )", board);
    REQUIRE(board.footprints.size() == 2);
    const Footprint& turned = board.footprints[0];
    // The pad runs along the footprint's own x, so its copper is 0.5 mm further along it.
    CHECK(turned.pads[0].offset == mm(1.5, 0));
    CHECK(board.nets[static_cast<std::size_t>(turned.pads[0].net)].name == "A");
    CHECK(turned.pads[1].offset == mm(5, 0));
    CHECK(turned.pads[1].shape == PadShape::Polygon);
    const Shape beside = padShape(turned, turned.pads[1]);
    // The hole stays where it is; of the copper 2.25 mm lie on one side of it and 0.75 on the other, along the board's y.
    const Point hole = padPosition(turned, turned.pads[1]);
    CHECK(std::abs((beside.max().y - static_cast<double>(hole.y)) - 2.25e6) < 2);
    CHECK(std::abs((static_cast<double>(hole.y) - beside.min().y) - 0.75e6) < 2);
    // The one on the back lies to the right of its place, as the file has it.
    const Footprint& back = board.footprints[1];
    const Shape shape = padShape(back, back.pads[0]);
    const double x = static_cast<double>(padPosition(back, back.pads[0]).x);
    CHECK(shape.max().x > x + 2.9e6);
    CHECK(std::abs(shape.min().x - (x - 0.1e6)) < 1e3);   // the anchor, 0.2 mm wide, is copper too
}

TEST_CASE("A KiCad pad drawn of several pieces is all of them", "[io][kicad]") {
    const auto areaOf = [](const std::vector<Point>& ring) {
        double twice = 0;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Point a = ring[i], b = ring[(i + 1) % ring.size()];
            twice += toMm(a.x) * toMm(b.y) - toMm(b.x) * toMm(a.y);
        }
        return std::abs(twice) / 2;
    };
    const auto pads = [](const std::string& primitives, const std::string& kind = "smd custom (at 0 0) (size 1 1) (layers \"F.Cu\" \"F.Paste\" \"F.Mask\")") {
        return io::importKicadFootprint("(footprint \"P\" (layer \"F.Cu\") (pad \"1\" " + kind + " (options (clearance outline) (anchor rect)) (primitives " + primitives + ")))").pads;
    };
    constexpr double pi = 3.14159265358979;
    // The anchor, a line with round ends and a filled circle with a rim, joined.
    auto one = pads("(gr_line (start 0 0) (end 3 0) (width 0.4)) (gr_circle (center 3 0) (end 3.5 0) (width 0.2) (fill yes))");
    REQUIRE(one.size() == 1);
    CHECK(one[0].width == Catch::Approx(fromMm(4.1)).margin(2000));
    // Between the anchor (to 0.5) and the circle (from 3 - 0.6, its rim cut by the line of 0.4) lies 0.4 x about 1.93.
    CHECK(areaOf(one[0].outline) == Catch::Approx(1 + pi * 0.36 + 0.4 * 1.93).epsilon(0.01));
    // Y up; an arc as KiCad's own test has it.
    one = pads("(gr_arc (start 0 0) (mid 0.704278 1.28373) (end 0.608513 2.744826) (width 0.7))");
    REQUIRE(one.size() == 1);
    CHECK(std::all_of(one[0].outline.begin(), one[0].outline.end(), [](Point p) { return p.y <= fromMm(0.5) + 1 && p.y >= -fromMm(3.12); }));
    // A ring: the hole stays free, joined to the outside by a cut.
    one = pads("(gr_circle (center 0 0) (end 2 0) (width 0.5) (fill no))", "smd custom (at 0 0) (size 0.2 0.2) (layers \"F.Cu\" \"F.Mask\")");
    REQUIRE(one.size() == 2);   // the ring, and the anchor in its middle as a pad of the same name
    CHECK(one[1].name == "1");
    CHECK(areaOf(one[0].outline) == Catch::Approx(pi * (2.25 * 2.25 - 1.75 * 1.75)).epsilon(0.01));
    CHECK(areaOf(one[1].outline) == Catch::Approx(0.04));
    CHECK(one[1].noPaste);
    Footprint part;
    part.pads = one;
    CHECK(distance(padShape(part, part.pads[0]), Shape::circle({1e6, 0}, 1e5)) > 6e5);
    CHECK(distance(padShape(part, part.pads[0]), Shape::circle({2e6, 0}, 1e5)) <= 0);
    // Without a mask the whole shape is covered, not only as much as the anchor.
    CHECK(pads("(gr_line (start 0 0) (end 3 0) (width 0.4))", "smd custom (at 0 0) (size 1 1) (layers \"F.Cu\")")[0].maskExpansion < -fromMm(3));
    // One polygon with the anchor in it keeps its corners; help for KiCad is no copper; what KiCad draws thick is thick.
    CHECK(pads("(gr_poly (pts (xy -1 -1) (xy 2 -1) (xy 2 1) (xy -1 1)) (width 0) (fill yes)) (gr_bbox (start -9 -9) (end 9 9))")[0].outline.size() == 4);
    CHECK(areaOf(pads("(gr_poly (pts (xy -1 -1) (xy 1 -1) (xy 1 1) (xy -1 1)) (width 0.2) (fill yes))")[0].outline) == Catch::Approx(4 + 8 * 0.1 + pi * 0.01).epsilon(0.002));
    CHECK(pads("(gr_bbox (start -9 -9) (end 9 9))")[0].shape == PadShape::Rect);
    // Through a hole and on a turned part of the back: the part beside comes on both sides, with the net and in its place.
    Board board;
    io::importKicadBoard(R"((kicad_pcb (version 20240108) (net 0 "") (net 1 "A") (gr_rect (start 0 0) (end 40 40) (layer "Edge.Cuts"))
      (footprint "G" (layer "B.Cu") (at 20 20) (property "Reference" "U2" (at 0 0 0))
        (pad "1" thru_hole custom (at 0 0) (size 1 1) (drill 0.5) (layers "*.Cu") (net 1 "A") (options (clearance outline) (anchor circle))
          (primitives (gr_circle (center 5 0) (end 5.5 0) (width 0) (fill yes)))))))", board);
    REQUIRE(board.footprints[0].pads.size() == 3);
    for (const Pad& pad : board.footprints[0].pads) CHECK(board.nets[static_cast<std::size_t>(pad.net)].name == "A");
    CHECK(board.footprints[0].pads[1].opposite != board.footprints[0].pads[2].opposite);
    const Shape beside = padShape(board.footprints[0], board.footprints[0].pads[1]);
    const double middle = static_cast<double>(padPosition(board.footprints[0], board.footprints[0].pads[0]).x);
    CHECK((beside.min().x + beside.max().x) / 2 - middle == Catch::Approx(5e6).margin(10));
}

TEST_CASE("Outlines with many holes become one polygon that covers the same", "[shape]") {
    std::vector<CopperPiece> pieces;
    // A grid of bars 10 x 10 mm with 16 windows, and an island in one of them.
    for (int i = 0; i <= 4; ++i) {
        const Coord at = fromMm(2.5 * i);
        pieces.push_back({{{at, 0}, {at, fromMm(10)}}, fromMm(0.5), false});
        pieces.push_back({{{0, at}, {fromMm(10), at}}, fromMm(0.5), false});
    }
    pieces.push_back({{{fromMm(1.25), fromMm(1.25)}}, fromMm(0.4), false});
    const auto outlines = unitedOutlines(pieces);
    REQUIRE(outlines.size() == 2);
    const Shape shape = Shape::polygon([&] { std::vector<Vec2> v; for (Point p : outlines[0]) v.push_back(toVec(p)); return v; }());
    for (int y = 0; y < 100; ++y) {
        for (int x = 0; x < 100; ++x) {
            const double mmX = 0.05 + 0.1 * x, mmY = 0.05 + 0.1 * y;
            const auto onBar = [](double v) { const double off = std::abs(std::remainder(v, 2.5)); return off < 0.24 ? 1 : off > 0.26 ? 0 : 2; };
            const int a = onBar(mmX), b = onBar(mmY);
            if (a == 2 || b == 2) continue;
            const Vec2 p{mmX * 1e6, mmY * 1e6};
            CHECK((distance(shape, Shape::circle(p, 1)) <= 0) == (a == 1 || b == 1));
        }
    }
    CHECK(unitedOutlines({}).empty());
}

TEST_CASE("A line over a name opens no bus group; a comma parts the names of one", "[schematic][kicad]") {
    CHECK(busMembers("~{RST}").empty());
    CHECK(busMembers("SPI{~{CS},SCK MOSI}") == std::vector<std::string>{"SPI.~{CS}", "SPI.SCK", "SPI.MOSI"});
    CHECK(busMembers("D[1..0]").size() == 2);
}

TEST_CASE("A clearance rule for the outer layers holds for the pours and the gaps there only", "[drc][kicad]") {
    Board board = square(20);
    board.copperLayers = 4;
    board.rules.clearance = fromMm(0.1);
    setCustomRules(board.rules, "(version 1)\n(rule outer (layer outer) (constraint clearance (min 0.4mm)))");
    const int a = board.addNet("A"), b = board.addNet("B");
    CHECK(board.clearanceBetween(a, b, 0) == fromMm(0.4));
    CHECK(board.clearanceBetween(a, b, 1) == fromMm(0.1));
    CHECK(board.clearanceBetween(a, b) == fromMm(0.4));
    board.footprints.push_back(test::testPoint("TP1", 10, 10, 1));
    board.footprints[0].pads[0].net = a;
    Zone zone;
    zone.net = b, zone.layer = 0, zone.clearance = fromMm(0.1), zone.keepIslands = true;
    board.zones.push_back(zone);
    fillZones(board);
    REQUIRE_FALSE(board.zones[0].fill.empty());
    CHECK(count(drc::check(board), "clearance") == 0);
}

TEST_CASE("Nets called otherwise on the board than in the schematic are no conflict while they go to the same pads", "[drc][kicad]") {
    Board board = square(20);
    const int a = board.addNet("/SIG"), b = board.addNet("/OTHER");
    place(board.schematic, "TP1", mm(0, 0)), place(board.schematic, "TP2", mm(12.7, 0));
    board.schematic.wires.push_back({mm(0, 0), mm(12.7, 0)});
    board.schematic.labels.push_back({"SIG", mm(0, 0)});
    for (int i = 1; i <= 2; ++i) {
        board.footprints.push_back(test::testPoint("TP" + std::to_string(i), 5.0 * i, 10));
        board.footprints.back().pads[0].net = a;
    }
    board.rules.severity["net_conflict"] = Severity::Error;
    CHECK(count(drc::check(board), "net_conflict") == 0);
    board.footprints[1].pads[0].net = b;
    CHECK(count(drc::check(board), "net_conflict") == 1);
}

TEST_CASE("Nothing of the net hangs in an opening of a hatched pour", "[drc][kicad]") {
    Board board = square(30);
    const int net = board.addNet("GND");
    Zone zone;
    zone.net = net, zone.layer = 0, zone.hatched = true, zone.hatchGap = fromMm(3), zone.hatchWidth = fromMm(0.4), zone.hatchAngle = 0;
    zone.padConnection = Zone::PadConnection::Thermal;
    board.zones.push_back(zone);
    // Moved step by step over a whole mesh, so that some stand in the middle of an opening.
    for (int i = 0; i < 6; ++i) {
        Via via;
        via.net = net, via.position = mm(4 + 3.9 * i, 5), via.diameter = fromMm(0.45), via.drill = fromMm(0.2);
        board.vias.push_back(via);
        board.footprints.push_back(test::testPoint("TP" + std::to_string(i + 1), 4 + 3.9 * i, 15, 0.8));
        board.footprints.back().pads[0].net = net;
    }
    fillZones(board);
    CHECK(count(drc::check(board), "unconnected") == 0);
    // It is still a mesh: less copper than half of the area.
    double area = 0;
    for (const auto& ring : board.zones[0].filled) {
        double twice = 0;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Point a = ring[i], b = ring[(i + 1) % ring.size()];
            twice += static_cast<double>(a.x) * static_cast<double>(b.y) - static_cast<double>(b.x) * static_cast<double>(a.y);
        }
        area += twice / 2;
    }
    CHECK(std::abs(area) / 1e12 < 450);
}
