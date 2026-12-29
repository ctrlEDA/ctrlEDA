// Pads and vias whose copper is not the same on every layer.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>

#include "ctrleda/core/Copper.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/Fabrication.h"
#include "ctrleda/io/KicadImport.h"
#include "ctrleda/io/Specctra.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

PadForm circle(double mm) { return {PadShape::Circle, fromMm(mm), fromMm(mm), 0.25, {}}; }

// Four layers, one pad of 1 mm with 3 mm inside and an oval of 2 x 1.2 mm on the far side, and a track beside it on `layer`.
Board sample(int layer, Side side = Side::Front) {
    Board board;
    board.name = "forms";
    board.copperLayers = 4;
    board.outline = {{0, 0}, {fromMm(20), 0}, {fromMm(20), fromMm(20)}, {0, fromMm(20)}};
    const int a = board.addNet("A"), b = board.addNet("B");
    Footprint part;
    part.reference = "J1", part.name = "one", part.position = {fromMm(10), fromMm(10)}, part.side = side;
    Pad pad;
    pad.name = "1", pad.type = PadType::ThroughHole, pad.shape = PadShape::Circle, pad.width = pad.height = fromMm(1), pad.drill = fromMm(0.5), pad.net = a;
    pad.forms[kInnerForms] = circle(3);
    pad.forms[kFarForm] = {PadShape::Oval, fromMm(2), fromMm(1.2), 0.25, {}};
    part.pads.push_back(pad);
    board.footprints.push_back(part);
    board.tracks.push_back({b, layer, {fromMm(5), fromMm(11.2)}, {fromMm(15), fromMm(11.2)}, fromMm(0.2)});
    return board;
}
int errors(const Board& board, const std::string& type) {
    const auto report = drc::check(board);
    return static_cast<int>(std::count_if(report.violations.begin(), report.violations.end(), [&](const auto& one) { return one.type == type; }));
}

}  // namespace

TEST_CASE("A pad has its own copper on inner layers and on the far side", "[forms]") {
    const Board board = sample(0);
    const Footprint& part = board.footprints[0];
    CHECK(padFormOn(4, part, part.pads[0], 0) == nullptr);
    CHECK(padFormOn(4, part, part.pads[0], 1)->width == fromMm(3));
    CHECK(padFormOn(4, part, part.pads[0], 3)->shape == PadShape::Oval);
    Footprint back = part;
    back.side = Side::Back;   // counted from the side the part lies on
    CHECK(padFormOn(4, back, back.pads[0], 3) == nullptr);
    CHECK(padFormOn(4, back, back.pads[0], 0)->shape == PadShape::Oval);
    Pad numbered = part.pads[0];
    numbered.forms[2] = circle(1.5);   // a layer said by itself goes before all inner ones
    CHECK(padFormOn(4, part, numbered, 2)->width == fromMm(1.5));
    CHECK(padFormOn(4, part, numbered, 1)->width == fromMm(3));

    // Three pieces of copper of one conductor, each on its own layers.
    const Connectivity joined = findConnectivity(board);
    REQUIRE(joined.items.size() == 4);
    CHECK(joined.group[0] == joined.group[1]);
    CHECK(joined.group[1] == joined.group[2]);
    for (int layer = 0; layer < 4; ++layer) {
        CHECK(std::count_if(joined.items.begin(), joined.items.end(), [&](const CopperItem& item) { return item.kind == CopperItem::Kind::Pad && item.onLayer(layer); }) == 1);
    }
}

TEST_CASE("Clearance and the ring round the hole are measured on each layer", "[forms]") {
    // The track is 1.2 mm from the middle: clear of the 1 mm on the front, in the 3 mm of the inner layers.
    CHECK(errors(sample(0), "clearance") + errors(sample(0), "short") == 0);
    CHECK(errors(sample(1), "clearance") + errors(sample(1), "short") > 0);
    CHECK(errors(sample(2), "clearance") + errors(sample(2), "short") > 0);
    CHECK(errors(sample(3), "clearance") + errors(sample(3), "short") == 0);
    Board thin = sample(0);
    thin.rules.minAnnularRing = fromMm(0.15);
    CHECK(errors(thin, "annular_ring") == 0);
    thin.footprints[0].pads[0].forms[2] = circle(0.7);
    CHECK(errors(thin, "annular_ring") == 1);
    // Two parts over each other from both sides do not touch where only their near sides are wide.
    Board bare = sample(0);
    bare.tracks.clear();
    bare.footprints[0].pads[0].forms[kInnerForms] = circle(0);
    const std::vector<CopperItem> items = collectCopper(bare);
    CHECK(std::count_if(items.begin(), items.end(), [](const CopperItem& item) { return item.wall && item.onLayer(1) && item.onLayer(2) && !item.onLayer(0) && !item.onLayer(3); }) == 1);
}

TEST_CASE("Vias of another size on some layers, in the files for the maker and in the board file", "[forms]") {
    Board board = sample(0, Side::Back);
    Via via{1, {fromMm(4), fromMm(4)}, fromMm(0.6), fromMm(0.3)};
    via.sizes[kInnerForms] = fromMm(0.45), via.sizes[kFarForm] = 0;
    board.vias.push_back(via);
    const Board again = io::readBoard(io::writeBoard(board));
    CHECK(again.vias[0] == via);
    CHECK(again.footprints[0].pads[0].forms == board.footprints[0].pads[0].forms);
    CHECK(viaDiameterOn(again, again.vias[0], 0) == fromMm(0.6));
    CHECK(viaDiameterOn(again, again.vias[0], 2) == fromMm(0.45));
    CHECK(viaDiameterOn(again, again.vias[0], 3) == 0);
    const auto files = io::fabricationFiles(again, "x");
    const auto has = [&](const char* file, const char* aperture) { return files.at(file).find(aperture) != std::string::npos; };
    CHECK(has("x-F_Cu.gbr", "C,0.6"));
    CHECK(has("x-F_Cu.gbr", "C,1.2"));       // the part lies on the back: its far side is the front, an oval drawn with a round pen
    CHECK(has("x-In1_Cu.gbr", "C,0.45"));
    CHECK(has("x-In1_Cu.gbr", "C,3"));
    CHECK(!has("x-B_Cu.gbr", "C,0.6"));
    CHECK(has("x-B_Cu.gbr", "C,1"));
    // The router outside gets the shape of each layer too.
    const std::string dsn = io::specctraDsn(again);
    CHECK(dsn.find("(circle In1.Cu 3000") != std::string::npos);
}

TEST_CASE("The padstacks of KiCad come over with every layer, turned round for a part on the back", "[forms][kicad]") {
    const auto board = [](const char* side) {
        return std::string(R"((kicad_pcb (version 20250901) (generator "pcbnew")
          (layers (0 "F.Cu" signal) (4 "In1.Cu" signal) (6 "In2.Cu" signal) (2 "B.Cu" signal)) (net 0 "") (net 1 "A")
          (footprint "x" (layer ")") + side + R"(") (at 10 10) (property "Reference" "J1" (at 0 0) (layer "F.SilkS"))
            (pad "1" thru_hole circle (at 0 0) (size 1 1) (drill 0.5) (layers "*.Cu" "*.Mask") (net 1 "A")
              (padstack (mode front_inner_back) (layer "Inner" (shape rect) (size 1.4 1.2)) (layer "B.Cu" (shape roundrect) (size 2 1.6) (roundrect_rratio 0.2))))
            (pad "2" thru_hole circle (at 3 0) (size 1 1) (drill 0.5) (layers "*.Cu" "*.Mask") (net 1 "A")
              (padstack (mode custom) (layer "In1.Cu" (shape circle) (size 1.5 1.5)) (layer "In2.Cu" (shape circle) (size 1 1)) (layer "B.Cu" (shape circle) (size 1.8 1.8)))))
          (via (at 5 5) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (padstack (mode front_inner_back) (layer "Inner" (size 0.5)) (layer "B.Cu" (size 0.8))))))";
    };
    for (const char* side : {"F.Cu", "B.Cu"}) {
        INFO(side);
        Board made;
        io::importKicadBoard(board(side), made);
        REQUIRE(made.footprints.size() == 1);
        const Footprint& part = made.footprints[0];
        const auto on = [&](int pad, int layer) { return formOf(padOnLayer(4, part, part.pads[static_cast<std::size_t>(pad)], layer)); };
        CHECK(on(0, 0) == circle(1));
        CHECK(on(0, 1).shape == PadShape::Rect);
        CHECK(on(0, 2).width == fromMm(1.4));
        CHECK(on(0, 3).shape == PadShape::RoundRect);
        CHECK(on(0, 3).cornerRatio == 0.2);
        CHECK(on(1, 0).width == fromMm(1));
        CHECK(on(1, 1).width == fromMm(1.5));
        CHECK(on(1, 2).width == fromMm(1));
        CHECK(on(1, 3).width == fromMm(1.8));
        REQUIRE(made.vias.size() == 1);
        CHECK(made.vias[0].sizes == std::map<int, Coord>{{kInnerForms, fromMm(0.5)}, {kFarForm, fromMm(0.8)}});
    }
}
