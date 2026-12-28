// Boards of Allegro, and pads that have copper on inner layers only where something comes to them.
#include <catch2/catch_test_macros.hpp>

#include <string>

#include "allegro_sample.h"
#include "ctrleda/core/Copper.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/AllegroImport.h"
#include "ctrleda/io/BoardFile.h"

using namespace ctrleda;
using namespace ctrleda::core;
using allegro_sample::smallBoard;

namespace {

int shorts(const Board& board) {
    int count = 0;
    for (const drc::Violation& one : drc::check(board).violations) count += one.type == "short" || one.type == "clearance";
    return count;
}

}  // namespace

TEST_CASE("A board of Allegro: layers, nets, vias, tracks, a pour and the outline", "[allegro]") {
    const std::string bytes = smallBoard();
    REQUIRE(io::isAllegroBoard(bytes.substr(0, 512)));
    REQUIRE_FALSE(io::isAllegroBoard("<?xml version=\"1.0\"?><eagle version=\"9\">"));
    Board board;
    io::KicadProjectReport report;
    io::importAllegroBoard(bytes, board, &report);
    REQUIRE(board.copperLayers == 4);
    REQUIRE(board.findNet("GND") > 0);
    REQUIRE(board.vias.size() == 2);
    REQUIRE(board.vias[0].diameter == fromMm(0.6096));
    REQUIRE(board.vias[0].drill == fromMm(0.3048));
    REQUIRE(board.vias[1].position.x - board.vias[0].position.x == fromMm(10.16));
    REQUIRE(board.vias[0].innerWhereUsed);
    REQUIRE(board.tracks.size() == 2);
    REQUIRE(board.outline.size() == 4);
    REQUIRE(board.zones.size() == 1);
    REQUIRE(board.zones[0].layer == 1);
    REQUIRE(board.zones[0].net == board.findNet("GND"));
    fillZones(board);
    REQUIRE(shorts(board) == 0);

    // It stays so in the file of ctrlEDA.
    const Board again = io::readBoard(io::writeBoard(board));
    REQUIRE(again.vias[0].innerWhereUsed);
}

TEST_CASE("A board of Allegro that is cut off or of another version is refused and nothing changes", "[allegro]") {
    const std::string bytes = smallBoard();
    Board board;
    board.name = "mine";
    for (std::size_t size = 0; size < bytes.size(); size += size < 0x1200 ? 512 : 37) {
        REQUIRE_THROWS(io::importAllegroBoard(bytes.substr(0, size), board, nullptr));
        REQUIRE(board.name == "mine");
    }
    std::string old = bytes;
    old[2] = 0x12;
    REQUIRE_THROWS(io::importAllegroBoard(old, board, nullptr));
    // Whatever stands in its words: it reads or it refuses, and never goes on for ever.
    for (std::size_t at = 0x1200; at < bytes.size(); at += 4) {
        std::string wrong = bytes;
        wrong[at] = static_cast<char>(wrong[at] ^ 0x5A);
        Board other;
        try { io::importAllegroBoard(wrong, other, nullptr); } catch (const std::exception&) {}
    }
}

TEST_CASE("On inner layers a via has a pad only where something of its net comes to it", "[allegro][copper]") {
    Board board;
    io::importAllegroBoard(smallBoard(), board, nullptr);
    const Via& via = board.vias[0];
    {
        const BareLayers bare(board);
        REQUIRE(bare.pad(0, via));
        REQUIRE(bare.pad(1, via));         // in the pour
        REQUIRE_FALSE(bare.pad(2, via));   // another net goes by
        REQUIRE(bare.pad(3, via));
        REQUIRE_FALSE(bare.pad(1, board.vias[1]));   // outside the pour
    }
    fillZones(board);
    REQUIRE(shorts(board) == 0);
    // Two pieces, one conductor.
    const Connectivity copper = findConnectivity(board);
    int walls = 0;
    for (std::size_t i = 0; i < copper.items.size(); ++i) {
        if (!copper.items[i].wall) continue;
        ++walls;
        REQUIRE(copper.group[i] == copper.group[i - 1]);
        REQUIRE_FALSE(copper.items[i].sharesLayer(copper.items[i - 1]));
    }
    REQUIRE(walls == 2);

    // With its pads on every layer the via comes too close to the track.
    REQUIRE(setInnerWhereUsed(board, true, true, false) == 2);
    REQUIRE(BareLayers(board).of(board.vias[0]) == 0);
    REQUIRE(shorts(board) > 0);
    REQUIRE(setInnerWhereUsed(board, true, true, true) == 2);
    REQUIRE(shorts(board) == 0);

    // A track of the net on that layer brings the pad back.
    Track own;
    own.net = via.net, own.layer = 2, own.width = fromMm(0.2);
    own.a = via.position, own.b = {via.position.x - fromMm(3), via.position.y};
    board.tracks.push_back(own);
    REQUIRE(BareLayers(board).pad(2, board.vias[0]));
}
