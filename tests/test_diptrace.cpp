// Boards and schematics of DipTrace.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include "ctrleda/io/Diptrace.h"
#include "diptrace_sample.h"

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
std::string nameWith(const Schematic& schematic, const std::string& pin) {
    for (const SchNet& net : findSchematicNets(schematic).nets) for (const auto& [reference, number] : net.pins) if (reference + "." + number == pin) return net.name;
    return {};
}

}  // namespace

TEST_CASE("A board of DipTrace: parts of both sides, copper, pours, rules", "[diptrace]") {
    for (const int version : {37, 41}) {
        INFO(version);
        const std::string bytes = diptrace_sample::board(version);
        REQUIRE(io::isDiptraceBoard(bytes));
        CHECK(!io::isDiptraceSchematic(bytes));
        Board made;
        io::KicadProjectReport report;
        io::importDiptraceBoard(bytes, made, &report);
        for (const std::string& note : report.notes) UNSCOPED_INFO(note);
        CHECK(report.notes.empty());
        CHECK(made.copperLayers == 2);
        CHECK(made.outline.size() == 4);
        REQUIRE(made.footprints.size() == 2);
        const Footprint &r = made.footprints[0], &c = made.footprints[1];
        CHECK(r.reference == "R1");
        CHECK(r.value == "10k");
        CHECK(r.name == "RES-0805");
        CHECK(r.fields.at("Maker") == "Yageo");
        CHECK(r.side == Side::Front);
        REQUIRE(r.pads.size() == 3);   // two pads and a hole
        CHECK(r.pads[0].type == PadType::Smd);
        CHECK(r.pads[2].type == PadType::Mechanical);
        CHECK(c.side == Side::Back);
        CHECK(c.pads[0].type == PadType::ThroughHole);
        CHECK(c.pads[0].drill == fromMm(0.6));
        // A net without a name gets one.
        CHECK(made.nets[static_cast<std::size_t>(r.pads[1].net)].name == "GND");
        CHECK(made.nets[static_cast<std::size_t>(r.pads[0].net)].name == "Net 0");
        CHECK(footprintPoint(r, r.pads[1].offset).x - r.position.x == fromMm(1.5));
        // A via where the track changes the layer, once.
        REQUIRE(made.tracks.size() == 2);
        CHECK(made.tracks[0].layer != made.tracks[1].layer);
        REQUIRE(made.vias.size() == 1);
        CHECK(made.vias[0].drill == fromMm(0.4));
        REQUIRE(made.zones.size() == 1);
        CHECK(made.zones[0].layer == 1);
        CHECK(made.zones[0].clearance == fromMm(0.3));
        CHECK(made.zones[0].padConnection == PadConnection::Thermal);
        REQUIRE(made.drawings.size() == 1);
        CHECK(made.drawings[0].text == "REV A");
        CHECK(made.drawings[0].rotation == Catch::Approx(90));
    }
}

TEST_CASE("A schematic of DipTrace: parts, ports, wires, nets by name on two sheets", "[diptrace]") {
    for (const int version : {31, 38}) {
        INFO(version);
        const std::string bytes = diptrace_sample::schematic(version);
        REQUIRE(io::isDiptraceSchematic(bytes));
        io::KicadProjectReport report;
        const Schematic made = io::importDiptraceSchematic(bytes, &report);
        for (const std::string& note : report.notes) UNSCOPED_INFO(note);
        CHECK(report.notes.empty());
        REQUIRE(made.children.size() == 1);
        CHECK(made.boxes[0].name == "Second");
        CHECK(netWith(made, "R1.1") == std::set<std::string>{"R1.1", "U1.1", "U1.2"});
        CHECK(nameWith(made, "R1.1") == "SIG");
        CHECK(netWith(made, "U1.3").size() <= 1);
        // The port names its net although the file gives the net no name, and the wire beside it reaches it.
        CHECK(nameWith(made, "R1.2") == "Net 1");
        const auto r = std::find_if(made.symbols.begin(), made.symbols.end(), [](const SchSymbol& one) { return one.reference == "R1"; });
        REQUIRE(r != made.symbols.end());
        CHECK(r->value == "10k");
        CHECK(r->footprint == "RES-0805");
        CHECK(r->fields.at("Maker") == "Yageo");
        CHECK(r->fields.at("datasheet") == "https://example.com/data.pdf");
        CHECK(std::any_of(r->symbol.graphics.begin(), r->symbol.graphics.end(), [](const SymbolGraphic& one) { return one.kind == SymbolGraphic::Kind::Arc; }));
        const auto u = std::find_if(made.symbols.begin(), made.symbols.end(), [](const SchSymbol& one) { return one.reference == "U1"; });
        REQUIRE(u != made.symbols.end());
        CHECK(u->symbol.pins[0].name == "~{RST}");
        CHECK(u->symbol.pins[0].type == PinType::Input);
        CHECK(made.children[0].symbols[0].unit != u->unit);
        CHECK(std::any_of(made.wires.begin(), made.wires.end(), [](const SchWire& wire) { return wire.bus; }));
        REQUIRE(made.texts.size() == 1);
        CHECK(made.texts[0].text == "Hello");
        CHECK(made.children[0].drawings.size() == 1);
    }
}

TEST_CASE("A board and a schematic of DipTrace with one name are one project", "[diptrace]") {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "ctrleda-diptrace";
    fs::create_directories(folder);
    std::ofstream(folder / "one.dip", std::ios::binary) << diptrace_sample::board();
    std::ofstream(folder / "one.dch", std::ios::binary) << diptrace_sample::schematic();
    std::ofstream(folder / "not.dip", std::ios::binary) << "something else";
    for (const char* name : {"one.dip", "one.dch"}) {
        const Board made = io::importDiptraceProject((folder / name).string());
        CHECK(made.name == "one");
        CHECK(made.footprints.size() == 2);
        CHECK(made.schematic.children.size() == 1);
    }
    CHECK_THROWS(io::importDiptraceProject((folder / "not.dip").string()));
    fs::remove_all(folder);
}

TEST_CASE("Damaged files of DipTrace end in a message, never in a hang", "[diptrace]") {
    const auto attempt = [](const std::string& bytes, bool board) {
        try {
            Board made;
            if (board) io::importDiptraceBoard(bytes, made);
            else io::importDiptraceSchematic(bytes);
        } catch (const std::exception&) {
        }
    };
    for (const bool board : {true, false}) {
        const std::string whole = board ? diptrace_sample::board() : diptrace_sample::schematic();
        for (std::size_t cut = 0; cut < whole.size(); cut += 7) attempt(whole.substr(0, cut), board);
        for (std::size_t at = 8; at < whole.size(); at += 5) {
            std::string bad = whole;
            bad[at] = static_cast<char>(bad[at] ^ 0x5A);
            attempt(bad, board);
        }
    }
    SUCCEED();
}
