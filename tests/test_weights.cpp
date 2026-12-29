// Checks beside those of clearances: sharp points of copper, how a part is soldered, which pins go together.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/SchCheck.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/KicadImport.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

Board plain() {
    Board board;
    board.name = "weights";
    board.outline = {{0, 0}, {fromMm(20), 0}, {fromMm(20), fromMm(20)}, {0, fromMm(20)}};
    return board;
}

int found(const Board& board, const std::string& type) {
    const auto report = drc::check(board);
    return static_cast<int>(std::count_if(report.violations.begin(), report.violations.end(), [&](const auto& one) { return one.type == type; }));
}

// Two parts of one pin each, the pins joined.
Board joined(PinType a, PinType b) {
    Board board = plain();
    const PinType types[] = {a, b};
    for (int i = 0; i < 2; ++i) {
        SchSymbol part;
        part.reference = "U" + std::to_string(i + 1), part.value = "x", part.position = {fromMm(20 + i * 20), fromMm(20)};
        SymbolPin pin;
        pin.number = "1", pin.name = "P", pin.type = types[i], pin.at = {0, 0};
        part.symbol.name = "one", part.symbol.pins = {pin};
        board.schematic.symbols.push_back(part);
    }
    SchWire wire;
    wire.a = pinPosition(board.schematic.symbols[0], board.schematic.symbols[0].symbol.pins[0]);
    wire.b = pinPosition(board.schematic.symbols[1], board.schematic.symbols[1].symbol.pins[0]);
    board.schematic.wires.push_back(wire);
    return board;
}

// How the two pins are said to go together: -1 not at all, 0 an error, 1 a warning.
int said(const Board& board) {
    int worst = -1;
    for (const SchProblem& one : checkSchematicOf(board)) {
        if (one.type != "pin_conflict" && one.type != "output_conflict") continue;
        worst = worst == 0 || !one.warning ? 0 : 1;
    }
    return worst;
}

}  // namespace

TEST_CASE("Copper that runs out into a sharp point is found", "[sliver]") {
    Board board = plain();
    const int a = board.addNet("A");
    const auto fan = [&](double top) {   // a square with a spike of 10 mm at its right side
        Board one = board;
        CopperItem item;
        item.kind = CopperItem::Kind::Pad, item.net = a, item.firstLayer = item.lastLayer = 0;
        item.shape.kind = Shape::Kind::Polygon;
        for (const auto& [x, y] : {std::pair{0.0, 0.0}, {4.0, 0.0}, {4.0, 2.0}, {14.0, 2.0}, {4.0, 2.0 + top}, {4.0, 8.0}, {0.0, 8.0}}) item.shape.points.push_back({static_cast<double>(fromMm(x)), static_cast<double>(fromMm(y))});
        return copperSlivers(one, {item}, 0);
    };
    const auto thin = fan(2);   // 11.3 degrees
    REQUIRE(thin.size() == 1);
    CHECK(thin[0].at == Point{fromMm(14), fromMm(2)});
    CHECK(thin[0].degrees > 11.2);
    CHECK(thin[0].degrees < 11.4);
    CHECK(fan(5).empty());      // 26.6 degrees
    CHECK(fan(0.05).empty());   // its foot is less than 0.08 mm wide: that is the width, not a point
    CHECK(copperSlivers(board, {}, 0).empty());
}

TEST_CASE("Two tracks that meet at a sharp angle leave no loose point when their ends are round", "[sliver]") {
    Board board = plain();
    const int a = board.addNet("A");
    board.tracks.push_back({a, 0, {fromMm(5), fromMm(5)}, {fromMm(15), fromMm(5)}, fromMm(0.5)});
    board.tracks.push_back({a, 0, {fromMm(5), fromMm(5)}, {fromMm(15), fromMm(7)}, fromMm(0.5)});
    CHECK(found(board, "copper_sliver") == 0);
}

TEST_CASE("How a footprint says it is soldered is held against its pads", "[mounting]") {
    Board board = plain();
    board.rules.severity["footprint_type"] = Severity::Warning;
    Footprint part;
    part.reference = "R1", part.name = "one", part.position = {fromMm(10), fromMm(10)}, part.mounting = Mounting::ThroughHole;
    Pad pad;
    pad.name = "1", pad.type = PadType::Smd, pad.width = pad.height = fromMm(1);
    part.pads.push_back(pad);
    board.footprints.push_back(part);
    CHECK(found(board, "footprint_type") == 1);
    CHECK(io::readBoard(io::writeBoard(board)).footprints[0].mounting == Mounting::ThroughHole);
    board.footprints[0].mounting = Mounting::Surface;
    CHECK(found(board, "footprint_type") == 0);
    Pad hole = pad;
    hole.name = "2", hole.type = PadType::ThroughHole, hole.drill = fromMm(0.5), hole.offset = {fromMm(3), 0};
    board.footprints[0].pads.push_back(hole);
    CHECK(found(board, "footprint_type") == 1);   // one plated hole is enough
    board.footprints[0].mounting = Mounting::Unsaid;
    CHECK(found(board, "footprint_type") == 0);
}

TEST_CASE("The rules say which pins may be joined", "[pinpairs]") {
    Board outputs = joined(PinType::Output, PinType::Output);
    CHECK(said(outputs) == 0);
    setPinPairWeight(outputs.rules.pinPairs, PinType::Output, PinType::Output, Severity::Warning);
    CHECK(said(outputs) == 1);
    setPinPairWeight(outputs.rules.pinPairs, PinType::Output, PinType::Output, Severity::Ignore);
    CHECK(said(outputs) == -1);
    CHECK(io::readBoard(io::writeBoard(outputs)).rules.pinPairs == outputs.rules.pinPairs);
    setPinPairWeight(outputs.rules.pinPairs, PinType::Output, PinType::Output, Severity::Error);
    CHECK(outputs.rules.pinPairs.empty());   // as usual again: nothing to keep

    Board inputs = joined(PinType::Input, PinType::Passive);
    CHECK(said(inputs) == -1);
    setPinPairWeight(inputs.rules.pinPairs, PinType::Passive, PinType::Input, Severity::Error);
    CHECK(said(inputs) == 0);

    // The order of the two says nothing, and the table goes for every pair of types.
    for (const PinType a : pinPairTypes()) for (const PinType b : pinPairTypes()) CHECK(usualPinPairWeight(a, b) == usualPinPairWeight(b, a));
}

TEST_CASE("The edge of the board may go through a castellated pad, and holes for heat say nothing of the soldering", "[mounting]") {
    Board board = plain();
    board.rules.severity["footprint_type"] = Severity::Warning;
    Footprint part;
    part.reference = "U1", part.name = "one", part.position = {fromMm(20), fromMm(10)};
    Pad pad;
    pad.name = "1", pad.type = PadType::ThroughHole, pad.shape = PadShape::Circle, pad.width = pad.height = fromMm(1.6), pad.drill = fromMm(0.8);
    part.pads.push_back(pad);
    board.footprints.push_back(part);
    CHECK(found(board, "edge_clearance") + found(board, "outside_board") == 1);
    board.footprints[0].pads[0].use = PadUse::Castellated;
    CHECK(found(board, "edge_clearance") + found(board, "outside_board") == 0);
    CHECK(io::readBoard(io::writeBoard(board)).footprints[0].pads[0].use == PadUse::Castellated);

    Pad land = pad;
    land.name = "2", land.type = PadType::Smd, land.drill = 0;
    board.footprints[0].position = {fromMm(10), fromMm(10)}, board.footprints[0].mounting = Mounting::Surface;
    board.footprints[0].pads.push_back(land);
    board.footprints[0].pads[0].use = PadUse::Heat;
    CHECK(found(board, "footprint_type") == 0);
    board.footprints[0].pads[0].use = PadUse::Usual;
    CHECK(found(board, "footprint_type") == 1);
}

TEST_CASE("The table of pins and the use of pads come over from KiCad", "[pinpairs]") {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "ctrleda-weights";
    fs::create_directories(folder);
    std::ofstream(folder / "w.kicad_pcb") << R"((kicad_pcb (version 20240108) (generator "pcbnew") (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (net 0 "")
  (gr_rect (start 0 0) (end 20 20) (stroke (width 0.1) (type default)) (fill none) (layer "Edge.Cuts"))
  (gr_poly (pts (xy 2 2) (xy 6 2) (xy 6 4) (xy 16 4) (xy 6 6) (xy 6 9) (xy 2 9)) (stroke (width 0) (type solid)) (fill solid) (layer "F.Cu"))
  (footprint "one" (layer "F.Cu") (at 10 14) (property "Reference" "U1" (at 0 0) (layer "F.SilkS")) (attr through_hole)
    (pad "1" thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8) (property pad_prop_castellated) (layers "*.Cu" "*.Mask"))
    (pad "2" smd rect (at 3 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask")))))";
    // As KiCad has it, only an output with an output is fine and an input with an input an error.
    std::ofstream(folder / "w.kicad_pro") << R"({"board": {"design_settings": {"rule_severities": {"copper_sliver": "warning", "footprint_type_mismatch": "error"}}}, "erc": {"pin_map": [
      [2,0,0,0,0,0,1,0,0,0,0,2],[0,0,0,1,0,0,1,0,2,2,2,2],[0,0,0,0,0,0,1,0,1,0,1,2],[0,1,0,0,0,0,1,1,2,1,1,2],[0,0,0,0,0,0,1,0,0,0,0,2],[0,0,0,0,0,0,0,0,0,0,0,2],
      [1,1,1,1,1,0,1,1,1,1,1,2],[0,0,0,1,0,0,1,0,0,0,0,2],[0,2,1,2,0,0,1,0,2,2,2,2],[0,2,0,1,0,0,1,0,2,0,0,2],[0,2,1,1,0,0,1,0,2,0,0,2],[2,2,2,2,2,2,2,2,2,2,2,2]]}})";
    const Board board = io::importKicadProject((folder / "w.kicad_pro").string());
    CHECK(board.rules.pinPairs == std::map<std::pair<std::string, std::string>, Severity>{{{"input", "input"}, Severity::Error}, {{"output", "output"}, Severity::Ignore}});
    REQUIRE(board.footprints.size() == 1);
    CHECK(board.footprints[0].mounting == Mounting::ThroughHole);
    CHECK(board.footprints[0].pads[0].use == PadUse::Castellated);
    CHECK(found(board, "copper_sliver") == 1);
    const auto report = drc::check(board);   // the castellated hole does not count, the land does
    CHECK(std::count_if(report.violations.begin(), report.violations.end(), [](const auto& one) { return one.type == "footprint_type" && one.severity == Severity::Error; }) == 1);
    fs::remove_all(folder);
}
