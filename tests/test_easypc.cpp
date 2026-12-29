// Boards and schematics of Easy-PC and DesignSpark PCB.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include "ctrleda/io/EasyPc.h"
#include "easypc_sample.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

std::set<std::string> netWith(const Schematic& schematic, const std::string& pin) {
    for (const SchNet& net : findSchematicNets(schematic).nets) {
        std::set<std::string> pins;
        for (const auto& [reference, number] : net.pins) if (reference[0] != '#') pins.insert(reference + "." + number);
        if (pins.count(pin)) return pins;
    }
    return {};
}

}  // namespace

TEST_CASE("A board of Easy-PC, old and new: layers, parts of both sides, routes, pours", "[easypc]") {
    for (const int version : {2200, 20000}) {
        INFO(version);
        const std::string bytes = easypc_sample::board(version);
        REQUIRE(io::isEasyPcBoard(bytes));
        CHECK(!io::isEasyPcSchematic(bytes));
        Board made;
        io::KicadProjectReport report;
        io::importEasyPcBoard(bytes, made, &report);
        for (const std::string& note : report.notes) UNSCOPED_INFO(note);
        CHECK(report.notes.empty());
        CHECK(made.copperLayers == 2);
        CHECK(made.outline.size() == 4);
        CHECK(made.cutouts.size() == (version > 12001 ? 1u : 0u));
        CHECK(made.rules.clearance == fromMm(0.2));
        CHECK(made.rules.trackWidth == fromMm(0.4));
        CHECK(made.rules.viaDrill == fromMm(0.4));

        REQUIRE(made.footprints.size() == 3);
        const Footprint &r = made.footprints[0], &j = made.footprints[1], &h = made.footprints[2];
        CHECK(r.reference == "R1");
        CHECK(r.value == "10k");
        CHECK(r.name == "0805");
        REQUIRE(r.pads.size() == 2);
        CHECK(r.pads[1].width == fromMm(1));
        CHECK(r.pads[1].height == fromMm(1.4));
        CHECK(r.pads[1].type == PadType::Smd);
        CHECK(made.nets[static_cast<std::size_t>(r.pads[1].net)].name == "SIG");
        if (version == 20000) CHECK(r.pads[0].maskExpansion == fromMm(0.05));
        CHECK(hasSilkReference(r));
        CHECK(j.side == Side::Back);
        CHECK(hasSilkReference(j));
        REQUIRE(j.pads.size() == 3);
        CHECK(j.pads[0].drill == fromMm(1));
        CHECK(j.pads[2].net == 0);
        CHECK(padPosition(j, j.pads[0]) == Point{fromMm(27.54), fromMm(10)});
        CHECK(std::any_of(j.graphics.begin(), j.graphics.end(), [](const FootprintGraphic& one) { return one.kind == FootprintGraphic::Kind::Circle && one.radius == fromMm(1); }));
        CHECK(h.pads[0].type == PadType::ThroughHole);

        REQUIRE(made.vias.size() == 1);
        CHECK(made.vias[0].position == Point{fromMm(15), fromMm(10)});
        const auto bent = std::find_if(made.tracks.begin(), made.tracks.end(), [](const Track& one) { return one.bow != 0; });
        REQUIRE(bent != made.tracks.end());
        CHECK(bent->layer == 1);
        // A quarter of a circle of 2 mm.
        CHECK(std::abs(static_cast<double>(bent->bow)) == Catch::Approx(2e6 * (1 - std::sqrt(0.5))).margin(10));
        CHECK(std::any_of(made.drawings.begin(), made.drawings.end(), [](const FootprintGraphic& one) { return one.text == "REV A" && one.layer == DrawLayer::Silkscreen; }));
        if (version == 20000) {
            REQUIRE(made.zones.size() == 1);
            CHECK(made.zones[0].layer == 1);
            CHECK(made.zones[0].name == "pour");
            CHECK(made.nets[static_cast<std::size_t>(made.zones[0].net)].name == "GND");
        }
    }
}

TEST_CASE("A schematic of Easy-PC, old and new: parts, signs of supply, wires", "[easypc]") {
    for (const int version : {2200, 20000}) {
        INFO(version);
        const std::string bytes = easypc_sample::schematic(version);
        REQUIRE(io::isEasyPcSchematic(bytes));
        io::KicadProjectReport report;
        const Schematic made = io::importEasyPcSchematic(bytes, &report);
        for (const std::string& note : report.notes) UNSCOPED_INFO(note);
        CHECK(report.notes.empty());   // also none about the pin that is alone on its net
        REQUIRE(made.symbols.size() == 4);
        CHECK(std::count_if(made.symbols.begin(), made.symbols.end(), [](const SchSymbol& one) { return one.symbol.power && one.value == "GND"; }) == 2);
        const auto r = std::find_if(made.symbols.begin(), made.symbols.end(), [](const SchSymbol& one) { return one.reference == "R1"; });
        REQUIRE(r != made.symbols.end());
        CHECK(r->value == "10k");
        CHECK(r->footprint == "0805");
        CHECK(netWith(made, "R1.1") == std::set<std::string>{"R1.1", "J1.2"});
        CHECK(netWith(made, "R1.2") == std::set<std::string>{"R1.2", "J1.1"});
        CHECK(netWith(made, "J1.3").size() <= 1);
        CHECK(std::any_of(made.texts.begin(), made.texts.end(), [](const SchText& one) { return one.text == "A lamp"; }));
    }
}

TEST_CASE("A project of Easy-PC opens by any of its files; damaged ones end in a message", "[easypc]") {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "ctrleda-easypc";
    fs::create_directories(folder);
    const auto write = [&](const char* name, const std::string& bytes) { std::ofstream(folder / name, std::ios::binary) << bytes; };
    write("lamp.pcb", easypc_sample::board());
    write("lamp.sch", easypc_sample::schematic());
    write("other name.prj", easypc_sample::project("LAMP.PCB", "Lamp.sch"));   // Windows does not mind the letters
    write("lost.prj", easypc_sample::project("nowhere.pcb", "nowhere.sch"));
    write("not.pcb", "something else");
    for (const char* name : {"lamp.pcb", "lamp.sch", "other name.prj"}) {
        const Board made = io::importEasyPcProject((folder / name).string());
        CHECK(made.footprints.size() == 3);
        CHECK(made.schematic.symbols.size() == 4);
    }
    CHECK_THROWS(io::importEasyPcProject((folder / "lost.prj").string()));
    CHECK_THROWS(io::importEasyPcProject((folder / "not.pcb").string()));
    fs::remove_all(folder);

    // One of a version nobody knows yet says so.
    std::string later = easypc_sample::Maker(true, 20000).contents();
    later.replace(4, 4, std::string("\x18\x79\0\0", 4));   // 31000
    Board none;
    CHECK_THROWS(io::importEasyPcBoard(compoundFile({{"Contents", later}, {"\x05" "FileType", "PCB Design"}}), none));

    for (const bool board : {true, false}) {
        for (const int version : {2200, 20000}) {
            const std::string whole = easypc_sample::Maker(board, version).contents();
            const auto attempt = [&](const std::string& contents) {
                try {
                    const std::string bytes = compoundFile({{"Contents", contents}, {"\x05" "FileType", board ? "PCB Design" : "Schematic Design"}});
                    Board made;
                    if (board) io::importEasyPcBoard(bytes, made);
                    else io::importEasyPcSchematic(bytes);
                } catch (const std::exception&) {
                }
            };
            for (std::size_t cut = 0; cut < whole.size(); cut += 37) attempt(whole.substr(0, cut));
            for (std::size_t at = 0; at < whole.size(); at += 5) {
                std::string bad = whole;
                bad[at] = static_cast<char>(bad[at] ^ (at % 2 ? 0xFF : 0x05));
                attempt(bad);
            }
        }
    }
}
