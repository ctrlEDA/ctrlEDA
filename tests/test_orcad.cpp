// Schematics of OrCAD Capture.
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

#include "allegro_sample.h"
#include "ctrleda/io/OrcadSchematic.h"
#include "orcad_sample.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

// The nets of all sheets, by the pins on them.
std::map<std::string, std::set<std::string>> netsOf(const Schematic& schematic) {
    std::map<std::string, std::set<std::string>> all;
    for (const SchNet& net : findSchematicNets(schematic).nets) {
        std::set<std::string> pins;
        for (const auto& [reference, number] : net.pins) pins.insert(reference + "." + number);
        for (const std::string& pin : pins) all[pin] = pins;
    }
    return all;
}

}  // namespace

TEST_CASE("A design of OrCAD Capture: parts, nets, sheets in sheets, one sheet used twice", "[orcad]") {
    for (const bool old : {false, true}) {
        INFO(old);
        const std::string bytes = orcad_sample::design(old);
        REQUIRE(io::isOrcadSchematic(bytes));
        io::KicadProjectReport report;
        const Schematic made = io::importOrcadSchematic(bytes, &report);
        for (const std::string& note : report.notes) UNSCOPED_INFO(note);
        CHECK(report.notes.empty());
        REQUIRE(made.symbols.size() == 1);
        const SchSymbol& r1 = made.symbols[0];
        CHECK(r1.reference == "R1");
        CHECK(r1.value == "10k");
        CHECK(r1.footprint == "R_0402");
        REQUIRE(r1.symbol.pins.size() == 2);
        CHECK(r1.symbol.pins[1].number == "2");
        CHECK(pinPosition(r1, r1.symbol.pins[1]) == Point{240 * 254'000, -100 * 254'000});
        REQUIRE(made.boxes.size() == 2);
        CHECK(made.boxes[0].name == "First");
        REQUIRE(made.boxes[0].pins.size() == 1);
        CHECK(made.boxes[0].pins[0].name == "SIG");
        REQUIRE(made.children.size() == 2);
        std::set<std::string> references;
        for (const Schematic& child : made.children) for (const SchSymbol& symbol : child.symbols) if (!symbol.symbol.power) references.insert(symbol.reference);
        CHECK(references == std::set<std::string>{"R2", "R3"});

        // MID and Mid are one net for Capture; it goes into the first use of the sheet, and not into the second.
        const auto nets = netsOf(made);
        REQUIRE(nets.count("R1.2"));
        CHECK(nets.at("R1.2") == std::set<std::string>{"R1.2", "R2.1"});
        CHECK(nets.at("R2.2") == std::set<std::string>{"R2.2", "R3.2"});
    }
}

TEST_CASE("A damaged design of OrCAD Capture is refused or read, and never goes on for ever", "[orcad]") {
    CHECK_FALSE(io::isOrcadSchematic("(pcb board.dsn (parser (string_quote \")))"));
    CHECK_THROWS(io::importOrcadSchematic("(pcb board.dsn)"));
    for (const bool old : {false, true}) {
        const std::string bytes = orcad_sample::design(old);
        for (std::size_t size = 0; size < bytes.size(); size += 211) {
            try { io::importOrcadSchematic(bytes.substr(0, size)); } catch (const std::exception&) {}
        }
        for (std::size_t at = 512; at < bytes.size(); at += 13) {
            std::string wrong = bytes;
            wrong[at] = static_cast<char>(wrong[at] ^ 0x5A);
            try { io::importOrcadSchematic(wrong); } catch (const std::exception&) {}
        }
    }
}

TEST_CASE("The schematic of Capture and the board of Allegro with one name come together", "[orcad][allegro]") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "ctrleda-cadence";
    std::filesystem::create_directories(folder);
    const auto write = [&](const char* name, const std::string& bytes) { std::ofstream(folder / name, std::ios::binary) << bytes; return (folder / name).string(); };
    const std::string sheet = write("job.DSN", orcad_sample::design()), board = write("job.brd", allegro_sample::smallBoard());
    for (const std::string& path : {sheet, board}) {
        const Board made = io::importCadenceProject(path);
        CHECK(made.name == "job");
        CHECK(made.vias.size() == 2);
        CHECK(made.schematic.symbols.size() == 1);
    }
    std::filesystem::remove_all(folder);
}
