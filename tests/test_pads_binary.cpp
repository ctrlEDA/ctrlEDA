// The files PADS keeps for itself, boards and schematics.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>

#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/TextBoards.h"
#include "ctrleda/io/TextSchematics.h"
#include "pads_binary_sample.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

std::set<std::string> netWith(const Schematic& schematic, const std::string& pin) {
    for (const SchNet& net : findSchematicNets(schematic).nets) {
        std::set<std::string> pins;
        for (const auto& [reference, number] : net.pins) pins.insert(reference + "." + number);
        if (pins.count(pin)) return pins;
    }
    return {};
}

// Cut anywhere or with any byte changed the file is read or refused; what was there before stays when it is refused.
template <typename Import>
void survives(const std::string& whole, Import import) {
    int refused = 0;
    const auto attempt = [&](const std::string& bytes) {
        try {
            import(bytes);
        } catch (const std::runtime_error& error) {
            ++refused;
            CHECK(!std::string(error.what()).empty());
        }
    };
    for (std::size_t length = 0; length < whole.size(); length += 13) attempt(whole.substr(0, length));
    CHECK(refused > 10);
    for (std::size_t i = 0; i < whole.size(); i += 3) {
        for (const char wrong : {'\xFF', '\x7F'}) {
            std::string bytes = whole;
            bytes[i] = wrong;
            attempt(bytes);
        }
    }
}

}  // namespace

TEST_CASE("A board as PADS Layout keeps it, of a new version and of an old one", "[padsbinary]") {
    for (const bool old : {false, true}) {
        INFO("old: " << old);
        const std::string bytes = pads_binary::board(old);
        REQUIRE(io::isTextBoard(bytes));
        CHECK(!io::isPadsSchematic(bytes));
        Board made;
        io::KicadProjectReport report;
        io::importPadsBoard(bytes, made, &report);
        for (const std::string& note : report.notes) CHECK(note.rfind("The clearance of the board is the least", 0) == 0);
        CHECK(made.copperLayers == 2);
        CHECK(made.outline.size() == 4);
        CHECK(made.rules.clearance == fromMm(0.15));
        CHECK(made.rules.trackWidth == fromMm(0.25));

        REQUIRE(made.footprints.size() == 2);
        const Footprint &r1 = made.footprints[0], &r2 = made.footprints[1];
        CHECK(r1.reference == "R1");
        CHECK(r1.side == Side::Front);
        CHECK(!r1.locked);
        CHECK(r2.reference == "R2");
        CHECK(r2.side == Side::Back);
        CHECK(r2.locked);
        REQUIRE(r1.pads.size() == 2);
        CHECK(r1.pads[0].name == (old ? "1" : "A"));   // the type calls them A and B, the footprint 1 and 2
        CHECK(std::set<Coord>{r1.pads[0].width, r1.pads[0].height} == std::set<Coord>{fromMm(1), fromMm(1.2)});
        CHECK(r1.pads[0].net == made.findNet("GND"));
        CHECK(r1.pads[1].net == made.findNet("SIG"));
        CHECK(r2.pads[0].net == made.findNet("SIG"));
        CHECK(!r1.graphics.empty());

        // The track, its bend and the way on the back meet both pads: the board has no fault.
        REQUIRE(made.vias.size() == 1);
        CHECK(made.vias[0].drill == fromMm(0.3));
        CHECK(made.vias[0].diameter == fromMm(0.7));   // the widest of its rings
        CHECK(made.tracks.size() > 6);
        for (const Track& track : made.tracks) {
            CHECK(track.net == made.findNet("SIG"));
            CHECK(track.width == (track.layer == 0 ? fromMm(0.2) : fromMm(0.3)));
        }
        const drc::Report checked = drc::check(made);
        for (const auto& one : checked.violations) UNSCOPED_INFO(one.message);
        CHECK(checked.violations.empty());

        REQUIRE(made.zones.size() == 1);
        CHECK(made.zones[0].net == made.findNet("GND"));
        CHECK(made.zones[0].layer == made.copperLayers - 1);
        CHECK(made.zones[0].outline.size() > 6);   // one of its corners is round
        CHECK(made.keepouts.size() == 1);
        CHECK(std::count_if(made.drawings.begin(), made.drawings.end(), [](const auto& text) { return text.text == "Rev A" || text.text == "x"; }) == 2);
    }
}

TEST_CASE("A schematic as PADS Logic keeps it", "[padsbinary]") {
    const std::string bytes = pads_binary::schematic();
    REQUIRE(io::isPadsSchematic(bytes));
    CHECK(io::isTextBoard(bytes));
    io::KicadProjectReport report;
    const Schematic made = io::importPadsSchematic(bytes, &report);
    for (const std::string& note : report.notes) UNSCOPED_INFO(note);
    CHECK(report.notes.empty());
    CHECK(netWith(made, "R1.2") == std::set<std::string>{"R1.2", "U1.1"});
    CHECK(netWith(made, "R1.1").count("R1.1") == 1);
    const auto part = [&](const std::string& reference, int unit) { return std::find_if(made.symbols.begin(), made.symbols.end(), [&](const SchSymbol& one) { return one.reference == reference && one.unit == unit; }); };
    REQUIRE(part("R1", 1) != made.symbols.end());
    CHECK(part("R1", 1)->value == "10k");
    REQUIRE(part("U1", 1) != made.symbols.end());
    REQUIRE(part("U1", 2) != made.symbols.end());
    CHECK(!part("U1", 1)->symbol.graphics.empty());   // its first piece is a circle
    CHECK(!part("U1", 1)->hideReference);
    CHECK(part("U1", 1)->hideValue);
    CHECK(std::any_of(part("U1", 2)->symbol.pins.begin(), part("U1", 2)->symbol.pins.end(), [](const SymbolPin& pin) { return pin.number == "4" && pin.name == "Y"; }));
    CHECK(std::count_if(made.wires.begin(), made.wires.end(), [](const SchWire& one) { return one.bus; }) == 1);
    CHECK(std::any_of(made.texts.begin(), made.texts.end(), [](const auto& text) { return text.text == "Hello"; }));
    CHECK(made.sheet.title == "Lamp");
}

TEST_CASE("Files of PADS that are cut or damaged are refused or read, never more", "[padsbinary]") {
    for (const bool old : {false, true}) {
        survives(pads_binary::board(old), [](const std::string& bytes) {
            Board board;
            board.name = "kept";
            try {
                io::importPadsBoard(bytes, board);
            } catch (const std::runtime_error&) {
                CHECK(board.name == "kept");
                CHECK(board.footprints.empty());
                throw;
            }
        });
    }
    survives(pads_binary::schematic(), [](const std::string& bytes) { io::importPadsSchematic(bytes); });

    std::string other = pads_binary::schematic();
    other[2] = '\x0B';
    CHECK_THROWS_AS(io::importPadsSchematic(other), std::runtime_error);
}

TEST_CASE("The board and the schematic PADS keeps under one name come as one project", "[padsbinary]") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "ctrleda-pads-binary";
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "lamp.pcb", std::ios::binary) << pads_binary::board();
    std::ofstream(folder / "lamp.sch", std::ios::binary) << pads_binary::schematic();
    for (const char* name : {"lamp.pcb", "lamp.sch"}) {
        const Board made = io::importTextBoard((folder / name).string());
        CHECK(made.footprints.size() == 2);
        CHECK(made.schematic.symbols.size() >= 3);
    }
    std::filesystem::remove_all(folder);
}

TEST_CASE("The text of PADS: a footprint in units of its own, parts called by a number", "[padsbinary]") {
    Board made;
    io::importPadsBoard("!PADS-POWERPCB-V9.5-MILS! X\n*PARTDECAL*\nA M 0 0 0 1 1 0 0\nT1 0 1 0 1\nPAD 0 1\n-2 1 R\nB I 0 0 0 1 1 0 0\nT100 0 100 0 1\nPAD 0 1\n-2 40 R\n"
                        "*PARTTYPE*\nTA A UND 0 0 0 0 Y\n\nTB B UND 0 0 0 0 Y\n\n*PART*\n1 TA 0 0 0 U N 0 -1 0 -1 0\n2 TB 500 0 0 U N 0 -1 0 -1 0\n*ROUTE*\n*SIGNAL* N1\n1.1 2.1\n*END*\n", made);
    REQUIRE(made.footprints.size() == 2);
    REQUIRE(made.footprints[0].pads.size() == 1);
    REQUIRE(made.footprints[1].pads.size() == 1);
    CHECK(made.footprints[0].pads[0].offset.x == fromMm(1));
    CHECK(made.footprints[0].pads[0].width == fromMm(1));
    CHECK(made.footprints[1].pads[0].offset.x == fromMm(2.54));
    CHECK(made.footprints[0].pads[0].net > 0);
    CHECK(made.footprints[0].pads[0].net == made.footprints[1].pads[0].net);
}

TEST_CASE("A board of PADS of an unknown version is told as that", "[padsbinary]") {
    std::string bytes = pads_binary::board();
    bytes[2] = 0x2B;
    CHECK(io::isTextBoard(bytes));
    Board made;
    try {
        io::importPadsBoard(bytes, made);
        FAIL("it was read");
    } catch (const std::runtime_error& error) {
        CHECK(std::string(error.what()).find("a version whose form is not known") != std::string::npos);
    }
}
