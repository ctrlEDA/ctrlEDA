#include <catch2/catch_test_macros.hpp>

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/Stitch.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/Fabrication.h"
#include "helpers.h"

#include <algorithm>
#include <cmath>
#include <set>

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

Board square(double side, int layers = 2) {
    Board board;
    board.copperLayers = layers;
    const Coord s = fromMm(side);
    board.outline = {{0, 0}, {s, 0}, {s, s}, {0, s}};
    return board;
}

Zone pourOf(int net, int layer) {
    Zone zone;
    zone.net = net;
    zone.layer = layer;
    zone.keepIslands = true;
    return zone;
}

std::set<std::string> errorsOf(const Board& board) {
    std::set<std::string> types;
    for (const drc::Violation& v : drc::check(board).violations) if (v.severity == Severity::Error) types.insert(v.type);
    return types;
}

double nearest(const Board& board) {
    double least = 1e18;
    for (std::size_t a = 0; a < board.vias.size(); ++a) {
        for (std::size_t b = a + 1; b < board.vias.size(); ++b) {
            least = std::min(least, std::hypot(static_cast<double>(board.vias[a].position.x - board.vias[b].position.x), static_cast<double>(board.vias[a].position.y - board.vias[b].position.y)));
        }
    }
    return least / 1e6;
}

}  // namespace

TEST_CASE("Vias stitch the pours of a net and keep every clearance", "[stitch]") {
    Board board = square(40);
    const int gnd = board.addNet("GND"), clk = board.addNet("CLK");
    Footprint part = test::chip("R1", 20, 20);
    part.pads[0].net = gnd, part.pads[1].net = clk;
    board.footprints.push_back(part);
    board.tracks.push_back({clk, 0, {fromMm(20.8), fromMm(20)}, {fromMm(35), fromMm(20)}, fromMm(0.3)});
    board.zones.push_back(pourOf(gnd, 0));
    fillZones(board);
    Board::Stitching how;
    how.name = "all", how.net = "GND", how.pitch = fromMm(5);
    CHECK(stitch(board, how) == 0);   // poured on one layer only
    board.zones.push_back(pourOf(gnd, 1));
    fillZones(board);
    for (const Board::Stitching::Pattern pattern : {Board::Stitching::Pattern::Grid, Board::Stitching::Pattern::Staggered, Board::Stitching::Pattern::Random}) {
        how.pattern = pattern;
        const int laid = stitch(board, how);
        CHECK(laid > 30);
        CHECK(static_cast<int>(board.vias.size()) == laid);   // those of before are gone
        if (pattern == Board::Stitching::Pattern::Random) CHECK(nearest(board) >= 5);
        fillZones(board);
        CHECK(errorsOf(board).empty());
    }
    // Only in an area; and by its name taken away, a via laid by hand stays.
    how.pattern = Board::Stitching::Pattern::Grid;
    how.area = {{fromMm(0), fromMm(0)}, {fromMm(12), fromMm(0)}, {fromMm(12), fromMm(12)}, {fromMm(0), fromMm(12)}};
    board.vias.push_back({gnd, {fromMm(30), fromMm(30)}, fromMm(0.6), fromMm(0.3)});
    const int inside = stitch(board, how);
    CHECK(inside >= 4);
    CHECK(inside <= 9);
    board.stitchings.push_back(how);
    const Board again = io::readBoard(io::writeBoard(board));
    CHECK(again.stitchings == board.stitchings);
    CHECK(again.vias == board.vias);
    CHECK(removeStitching(board, "all") == inside);
    CHECK(board.vias.size() == 1);
}

TEST_CASE("Guard vias stand in rows on both sides of a track", "[stitch]") {
    Board board = square(40);
    const int gnd = board.addNet("GND"), clk = board.addNet("CLK"), other = board.addNet("DATA");
    board.tracks.push_back({clk, 0, {fromMm(5), fromMm(20)}, {fromMm(35), fromMm(20)}, fromMm(0.3)});
    board.tracks.push_back({other, 0, {fromMm(5), fromMm(5)}, {fromMm(35), fromMm(5)}, fromMm(0.3)});
    board.zones = {pourOf(gnd, 0), pourOf(gnd, 1)};
    fillZones(board);
    Board::Stitching how;
    how.name = "guard", how.net = "GND", how.pitch = fromMm(3), how.guarded = {"CLK*"}, how.gap = fromMm(0.5);
    CHECK(stitch(board, how) == 20);
    int above = 0;
    for (const Via& via : board.vias) {
        const double off = std::abs(toMm(via.position.y) - 20);
        CHECK(std::abs(off - (0.15 + 0.5 + toMm(via.diameter) / 2)) < 0.01);
        above += via.position.y > fromMm(20);
    }
    CHECK(above == 10);
    fillZones(board);
    CHECK(errorsOf(board).empty());
}

TEST_CASE("Thieving is dots of copper that join nothing", "[stitch]") {
    Board board = square(20);
    const int gnd = board.addNet("GND");
    board.tracks.push_back({gnd, 0, {fromMm(3), fromMm(10)}, {fromMm(17), fromMm(10)}, fromMm(0.5)});
    Zone zone = pourOf(0, 0);
    zone.keepIslands = false;
    zone.thieving = true;
    zone.minWidth = fromMm(1), zone.hatchGap = fromMm(0.5), zone.clearance = fromMm(1);
    board.zones.push_back(zone);
    fillZones(board);
    const Zone& poured = board.zones[0];
    REQUIRE(poured.fill.size() > 80);
    for (const auto& [from, to] : poured.fill) {
        CHECK(from == to);
        CHECK(pointSegmentDistance(toVec(from), {3e6, 10e6}, {17e6, 10e6}) / 1e6 >= 0.25 + 1 + 0.5 - 0.001);
    }
    CHECK(errorsOf(board).empty());
    const Board again = io::readBoard(io::writeBoard(board));
    REQUIRE(again.zones.size() == 1);
    CHECK(again.zones[0].thieving);
    CHECK(again.zones[0].fill.size() == poured.fill.size());
}

TEST_CASE("A back drill takes the copper of its layers away and is drilled apart", "[stitch]") {
    Board board = square(20, 4);
    const int sig = board.addNet("SIG");
    Via via{sig, {fromMm(10), fromMm(10)}, fromMm(0.6), fromMm(0.3)};
    via.backDrill = fromMm(0.5), via.backDrillFromBack = true, via.backDrillTo = 2;
    board.vias.push_back(via);
    board.tracks.push_back({sig, 0, {fromMm(5), fromMm(10)}, via.position, fromMm(0.2)});
    board.tracks.push_back({sig, 1, via.position, {fromMm(15), fromMm(10)}, fromMm(0.2)});
    CHECK(viaOnLayer(board, via, 1));
    CHECK_FALSE(viaOnLayer(board, via, 2));
    CHECK_FALSE(viaOnLayer(board, via, 3));
    CHECK(errorsOf(board).empty());
    auto files = io::fabricationFiles(board, "t");
    REQUIRE(files.count("t-BackDrill-B_Cu-In2_Cu.drl"));
    CHECK(files["t-BackDrill-B_Cu-In2_Cu.drl"].find("T1C0.500") != std::string::npos);
    CHECK(files["t-PTH.drl"].find("T1C0.300") != std::string::npos);
    CHECK(files["t-via-notes.txt"].find("Back drilling from B.Cu through In2.Cu: 1") != std::string::npos);
    CHECK(io::readBoard(io::writeBoard(board)).vias == board.vias);
    // The track on the layer drilled away is joined no more, and the bore runs into it.
    board.tracks[1].layer = 2;
    CHECK(errorsOf(board).count("back_drill") == 1);
    board.tracks[1].layer = 1;
    board.vias[0].backDrill = fromMm(0.2);
    CHECK(errorsOf(board).count("back_drill") == 1);
}

TEST_CASE("Micro vias are stacked one on another", "[stitch]") {
    Board board = square(20, 6);
    const int sig = board.addNet("SIG");
    CHECK_THROWS(microViaStack(board, sig, {}, 0, 3));   // no size of micro vias in the rules
    board.rules.microViaDiameter = fromMm(0.3), board.rules.microViaDrill = fromMm(0.1);
    board.vias = microViaStack(board, sig, {fromMm(10), fromMm(10)}, 0, 3);
    REQUIRE(board.vias.size() == 3);
    for (const Via& via : board.vias) CHECK(viaIsMicro(board, via));
    board.tracks.push_back({sig, 0, {fromMm(5), fromMm(10)}, {fromMm(10), fromMm(10)}, fromMm(0.2)});
    board.tracks.push_back({sig, 3, {fromMm(10), fromMm(10)}, {fromMm(15), fromMm(10)}, fromMm(0.2)});
    CHECK(errorsOf(board).count("hole_to_hole") == 0);
    CHECK(errorsOf(board).count("unconnected") == 0);
}
