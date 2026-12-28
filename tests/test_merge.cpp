#include <catch2/catch_test_macros.hpp>

#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/Merge.h"
#include "helpers.h"

#include <algorithm>

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

Board common() {
    Board board;
    board.name = "m";
    board.setRectangularOutline(fromMm(50), fromMm(40));
    const int gnd = board.addNet("GND");
    for (int i = 1; i <= 3; ++i) {
        Footprint part = test::chip("R" + std::to_string(i), 10.0 * i, 10);
        part.value = "10k";
        part.pads[0].net = gnd;
        board.footprints.push_back(part);
    }
    board.tracks.push_back({gnd, 0, {fromMm(9.2), fromMm(10)}, {fromMm(9.2), fromMm(20)}, fromMm(0.2)});
    return board;
}

const Footprint* part(const Board& board, const std::string& reference) {
    const int index = board.findFootprint(reference);
    return index < 0 ? nullptr : &board.footprints[static_cast<std::size_t>(index)];
}

}  // namespace

TEST_CASE("Two versions of a board are put together part by part", "[merge]") {
    const Board base = common();
    Board ours = base, theirs = base;
    // Different things on both sides, some of one part.
    ours.footprints[0].value = "22k";
    ours.tracks.push_back({1, 1, {fromMm(5), fromMm(5)}, {fromMm(15), fromMm(5)}, fromMm(0.3)});
    ours.rules.clearance = fromMm(0.15);
    theirs.footprints[0].position = {fromMm(12), fromMm(14)};
    theirs.footprints.erase(theirs.footprints.begin() + 2);
    theirs.tracks.clear();
    theirs.vias.push_back({1, {fromMm(30), fromMm(30)}, fromMm(0.6), fromMm(0.3)});
    theirs.rules.trackWidth = fromMm(0.3);
    const io::MergeResult merged = io::mergeBoards(io::writeBoard(base), io::writeBoard(ours), io::writeBoard(theirs));
    CHECK(merged.conflicts.empty());
    CHECK(merged.fromTheirs >= 5);
    const Board made = io::readBoard(merged.text);
    REQUIRE(part(made, "R1"));
    CHECK(part(made, "R1")->value == "22k");
    CHECK(part(made, "R1")->position == Point{fromMm(12), fromMm(14)});
    CHECK_FALSE(part(made, "R3"));
    CHECK(made.tracks.size() == 1);       // theirs took one away, ours drew one
    CHECK(made.tracks[0].layer == 1);
    CHECK(made.vias.size() == 1);
    CHECK(made.rules.clearance == fromMm(0.15));
    CHECK(made.rules.trackWidth == fromMm(0.3));
}

TEST_CASE("What both sides changed differently is told and chosen", "[merge]") {
    const Board base = common();
    Board ours = base, theirs = base;
    ours.footprints[0].value = "22k", theirs.footprints[0].value = "33k";
    ours.footprints.erase(ours.footprints.begin() + 1);
    theirs.footprints[1].value = "47k";
    const std::string a = io::writeBoard(base), b = io::writeBoard(ours), c = io::writeBoard(theirs);
    io::MergeResult merged = io::mergeBoards(a, b, c);
    REQUIRE(merged.conflicts.size() == 2);
    CHECK(merged.conflicts[0].what == "footprint R1 on the board: value");
    CHECK(merged.conflicts[0].base == "10k");
    CHECK(merged.conflicts[0].ours == "22k");
    CHECK(merged.conflicts[0].theirs == "33k");
    CHECK_FALSE(merged.conflicts[0].tookTheirs);
    CHECK(merged.conflicts[1].ours == "(removed)");
    CHECK(merged.conflicts[1].tookTheirs);   // what was worked on stays
    CHECK(part(io::readBoard(merged.text), "R1")->value == "22k");
    CHECK(part(io::readBoard(merged.text), "R2")->value == "47k");
    merged = io::mergeBoards(a, b, c, {{merged.conflicts[0].path, true}, {merged.conflicts[1].path, false}});
    CHECK(part(io::readBoard(merged.text), "R1")->value == "33k");
    CHECK_FALSE(part(io::readBoard(merged.text), "R2"));
    // Merged with itself nothing changes; nonsense is refused.
    CHECK(io::mergeBoards(a, b, b).text == b);
    CHECK(io::mergeBoards(a, a, c).text == c);
    CHECK_THROWS(io::mergeBoards("nonsense", b, c));
}

TEST_CASE("Parts both sides added under one reference are kept apart", "[merge]") {
    const Board base = common();
    Board ours = base, theirs = base;
    ours.footprints.push_back(test::chip("R4", 20, 30));
    theirs.footprints.push_back(test::chip("R4", 40, 30));
    theirs.footprints.push_back(test::chip("C1", 45, 30));
    ours.footprints.push_back(test::chip("C1", 45, 30));   // the same part: once
    const io::MergeResult merged = io::mergeBoards(io::writeBoard(base), io::writeBoard(ours), io::writeBoard(theirs));
    const Board made = io::readBoard(merged.text);
    CHECK(merged.renamed == std::vector<std::string>{"R4 -> R5"});
    CHECK(merged.conflicts.empty());
    CHECK(made.footprints.size() == 6);
    REQUIRE(part(made, "R5"));
    CHECK(part(made, "R5")->position.x == fromMm(40));
    CHECK(part(made, "R4")->position.x == fromMm(20));
}
