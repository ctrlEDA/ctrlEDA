// Boards and schematics of CADSTAR.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include "cadstar_sample.h"
#include "ctrleda/io/Cadstar.h"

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

}  // namespace

TEST_CASE("A board of CADSTAR: layers, parts of both sides, routes, pours, areas", "[cadstar]") {
    const std::string text = cadstar_sample::board();
    REQUIRE(io::isCadstarBoard(text));
    CHECK(!io::isCadstarSchematic(text));
    Board made;
    io::KicadProjectReport report;
    io::importCadstarBoard(text, made, &report);
    for (const std::string& note : report.notes) UNSCOPED_INFO(note);
    CHECK(report.notes.empty());
    CHECK(made.copperLayers == 4);
    CHECK(made.outline.size() == 4);
    CHECK(made.cutouts.size() == 1);
    CHECK(made.rules.clearance == fromMm(0.18));
    CHECK(made.rules.edgeClearance == fromMm(0.4));
    CHECK(made.rules.trackWidth == fromMm(0.2));
    REQUIRE(made.rules.classes.size() == 1);
    CHECK(made.rules.classes[0].trackWidth == fromMm(0.6));

    REQUIRE(made.footprints.size() == 2);
    const Footprint &r = made.footprints[0], &j = made.footprints[1];
    CHECK(r.reference == "R1");
    CHECK(r.value == "10k");
    CHECK(r.name == "RES-0805 (wave)");
    CHECK(r.fields.at("Maker") == "Yageo");
    REQUIRE(r.pads.size() == 2);
    CHECK(r.pads[0].width == fromMm(1.4));
    CHECK(r.pads[0].maskExpansion == fromMm(0.05));
    CHECK(j.side == Side::Back);
    REQUIRE(j.pads.size() == 3);
    // The part names the pins, a pad of the board alone has no name.
    CHECK(j.pads[0].name == "L");
    CHECK(j.pads[2].name.empty());
    CHECK(j.pads[0].innerWhereUsed);
    CHECK(j.pads[1].drill == fromMm(1.4));
    CHECK(j.pads[1].drillHeight == fromMm(0.8));
    CHECK(j.pads[2].type == PadType::Mechanical);
    // Mirrored first, then turned: the second pin is below the first.
    const Point second = footprintPoint(j, j.pads[1].offset);
    CHECK(second.x == j.position.x);
    CHECK(second.y == j.position.y - fromMm(3));

    const auto net = [&](const Pad& pad) { return made.nets[static_cast<std::size_t>(pad.net)].name; };
    CHECK(net(r.pads[1]) == "SIG");
    CHECK(net(j.pads[1]) == "GND");
    REQUIRE(made.vias.size() == 1);
    CHECK(made.vias[0].from == 0);
    CHECK(made.vias[0].to == 1);
    CHECK(std::any_of(made.tracks.begin(), made.tracks.end(), [](const Track& one) { return one.bow != 0 && one.layer == 1; }));
    // The wider piece is drawn shorter by half of the difference, and the route still leads from end to end.
    std::set<std::pair<Coord, Coord>> ends;
    for (const Track& one : made.tracks) if (one.layer == 1) for (Point p : {one.a, one.b}) if (!ends.insert({p.x, p.y}).second) ends.erase({p.x, p.y});
    CHECK(ends.size() == 2);

    // The pour, the plane, and a piece of copper as it is.
    REQUIRE(made.zones.size() == 3);
    CHECK(made.zones[0].hatched);
    CHECK(made.zones[0].hatchGap == fromMm(0.75));
    CHECK(made.zones[0].layer == 3);
    CHECK(made.zones[1].layer == 2);
    CHECK(made.zones[2].solid);
    REQUIRE(made.keepouts.size() == 1);
    CHECK(made.keepouts[0].layer == 0);
    REQUIRE(made.drawings.size() == 3);
    CHECK(made.drawings[0].kind == FootprintGraphic::Kind::Arc);
    CHECK(made.drawings[1].text == "Rev B");
    CHECK(made.drawings[1].back);
    CHECK(!made.drawings[1].mirrored);
    CHECK(made.drawings[2].points[1].x - made.drawings[2].points[0].x == fromMm(2));
}

TEST_CASE("A schematic of CADSTAR: gates, swapped pins, supplies, a bus, nets on two sheets", "[cadstar]") {
    const std::string text = cadstar_sample::schematic();
    REQUIRE(io::isCadstarSchematic(text));
    io::KicadProjectReport report;
    const Schematic made = io::importCadstarSchematic(text, &report);
    for (const std::string& note : report.notes) UNSCOPED_INFO(note);
    CHECK(report.notes.empty());
    REQUIRE(made.children.size() == 1);
    CHECK(made.boxes[0].name == "Second");
    CHECK(netWith(made, "U1.3") == std::set<std::string>{"U1.3", "U1.4"});
    // The line from R2 to U1 runs over both pins of R1, and joins neither.
    CHECK(netWith(made, "R2.2") == std::set<std::string>{"R2.2", "U1.1"});
    CHECK(netWith(made, "R1.2").count("R2.1") == 1);   // pin 1 of the drawing is called 2 there
    CHECK(netWith(made, "R1.1").size() <= 1);
    const auto part = [](const Schematic& sheet, const std::string& reference) { return std::find_if(sheet.symbols.begin(), sheet.symbols.end(), [&](const SchSymbol& one) { return one.reference == reference; }); };
    const auto r2 = part(made, "R2"), u1 = part(made, "U1"), other = part(made.children[0], "U1");
    REQUIRE(r2 != made.symbols.end());
    CHECK(r2->value == "22k");
    CHECK(r2->footprint == "RES-0805 (wave)");
    CHECK(r2->symbol.pins[0].length == fromMm(1.27));
    REQUIRE(u1 != made.symbols.end());
    CHECK(u1->symbol.pins[2].name == "~{Y}");
    CHECK(u1->symbol.pins[0].type == PinType::Input);
    REQUIRE(other != made.children[0].symbols.end());
    CHECK(other->unit == 2);
    CHECK(other->rotation == 90);
    CHECK(other->mirror);
    CHECK(std::any_of(made.symbols.begin(), made.symbols.end(), [](const SchSymbol& one) { return one.symbol.power && one.value == "GND"; }));
    CHECK(std::any_of(made.wires.begin(), made.wires.end(), [](const SchWire& one) { return one.bus; }));
    CHECK(std::any_of(made.texts.begin(), made.texts.end(), [](const SchText& one) { return one.text == "Sheet 1"; }));
    REQUIRE(made.children[0].drawings.size() == 1);
    CHECK(made.children[0].drawings[0].kind == SymbolGraphic::Kind::Circle);
}

TEST_CASE("A board and a schematic of CADSTAR with one name are one project; damaged ones end in a message", "[cadstar]") {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "ctrleda-cadstar";
    fs::create_directories(folder);
    std::ofstream(folder / "one.cpa", std::ios::binary) << cadstar_sample::board();
    std::ofstream(folder / "one.csa", std::ios::binary) << cadstar_sample::schematic();
    std::ofstream(folder / "not.cpa", std::ios::binary) << "something else";
    for (const char* name : {"one.cpa", "one.csa"}) {
        const Board made = io::importCadstarProject((folder / name).string());
        CHECK(made.footprints.size() == 2);
        CHECK(made.schematic.children.size() == 1);
    }
    CHECK_THROWS(io::importCadstarProject((folder / "not.cpa").string()));
    fs::remove_all(folder);
    for (const bool board : {true, false}) {
        const std::string whole = board ? cadstar_sample::board() : cadstar_sample::schematic();
        const auto attempt = [&](const std::string& text) {
            try {
                Board made;
                if (board) io::importCadstarBoard(text, made);
                else io::importCadstarSchematic(text);
            } catch (const std::exception&) {
            }
        };
        for (std::size_t cut = 0; cut < whole.size(); cut += 97) attempt(whole.substr(0, cut));
        for (std::size_t at = 12; at < whole.size(); at += 11) {
            std::string bad = whole;
            bad[at] = bad[at] == '0' ? '9' : bad[at] == '(' ? ' ' : '0';
            attempt(bad);
        }
    }
}
