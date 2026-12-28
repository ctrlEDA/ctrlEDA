#include <catch2/catch_test_macros.hpp>

#include "ctrleda/core/BasicLibrary.h"
#include "ctrleda/core/Copper.h"
#include "ctrleda/core/PartsTable.h"
#include "ctrleda/core/PinSwap.h"
#include "ctrleda/core/SchCheck.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/Blocks.h"
#include "ctrleda/io/BoardFile.h"
#include "helpers.h"

#include <algorithm>
#include <set>

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

constexpr Coord g = kSchematicGrid;

// A resistor and a LED in series between VCC and GND, on the board side by side with a track between them.
struct Lamp {
    Board board;
    std::map<std::string, Footprint> library = basicFootprints();
    Lamp() {
        const std::map<std::string, SymbolDef> symbols = basicSymbols();
        const Coord s = fromMm(60);
        board.outline = {{0, 0}, {s, 0}, {s, s}, {0, s}};
        Schematic& sheet = board.schematic;
        const auto place = [&](const char* name, Point at, const char* footprint) {
            SchSymbol symbol = makeSchSymbol(sheet, symbols.at(name));
            symbol.position = at;
            symbol.footprint = footprint;
            sheet.symbols.push_back(symbol);
        };
        place("R", {40 * g, 80 * g}, "R_0603");
        place("LED", {40 * g, 60 * g}, "LED_0603");
        const auto pin = [&](std::size_t symbol, std::size_t p) { return pinPosition(sheet.symbols[symbol], sheet.symbols[symbol].symbol.pins[p]); };
        sheet.labels.push_back({"VCC", pin(0, 0)});
        sheet.labels.push_back({"LAMP", pin(0, 1)});
        sheet.labels.push_back({"LAMP", pin(1, 0)});
        sheet.labels.push_back({"GND", pin(1, 1)});
        io::applyNetlist(board, io::schematicNetlist(sheet), library);
        board.footprints[0].position = {fromMm(10), fromMm(10)};
        board.footprints[1].position = {fromMm(14), fromMm(10)};
        const int lamp = board.findNet("LAMP");
        Point ends[2];
        int n = 0;
        for (const Footprint& footprint : board.footprints) for (const Pad& pad : footprint.pads) if (pad.net == lamp && n < 2) ends[n++] = padPosition(footprint, pad);
        board.tracks.push_back({lamp, 0, ends[0], ends[1], fromMm(0.2)});
    }
};

std::string netOf(const Board& board, const std::string& reference, const std::string& pad) {
    const int index = board.findFootprint(reference);
    if (index < 0) return "?";
    for (const Pad& one : board.footprints[static_cast<std::size_t>(index)].pads) if (one.name == pad) return board.nets[static_cast<std::size_t>(one.net)].name;
    return "?";
}

int connections(const Board& board) {
    int open = 0;
    for (const drc::Violation& v : drc::check(board).violations) open += v.type == "unconnected" || v.type == "short";
    return open;
}

}  // namespace

TEST_CASE("A block keeps a piece of the schematic with its place on the board and goes in again", "[blocks]") {
    Lamp lamp;
    const std::string r = lamp.board.schematic.symbols[0].reference, d = lamp.board.schematic.symbols[1].reference;
    io::DesignBlock block = io::makeBlock(lamp.board, lamp.board.schematic, "Lamp", true);
    block.description = "A LED with its resistor";
    CHECK(block.board.footprints.size() == 2);
    CHECK(block.board.tracks.size() == 1);
    block = io::readBlock(io::writeBlock(block));
    CHECK(block.name == "Lamp");
    CHECK(block.description == "A LED with its resistor");
    CHECK_THROWS(io::readBlock("{}"));
    CHECK_THROWS(io::readBlock("nonsense"));

    // Onto the same sheet: new references; the nets with the same names are joined, so it is one LAMP net.
    Board board = lamp.board;
    io::BlockPlace place;
    place.at = {120 * g, 90 * g};
    place.boardAt = {fromMm(30), fromMm(30)};
    io::BlockReport report = io::insertBlock(board, block, place, lamp.library);
    REQUIRE(report.references.size() == 2);
    CHECK(report.references[r] == "R2");
    CHECK(report.group > 0);
    CHECK(report.tracks == 1);
    CHECK(board.schematic.symbols.size() == 4);
    CHECK(board.footprints.size() == 4);
    CHECK(board.tracks.size() == 2);
    CHECK(netOf(board, report.references[r], "1") == netOf(board, r, "1"));
    const Footprint& laid = board.footprints[static_cast<std::size_t>(board.findFootprint(report.references[d]))];
    const Footprint& other = board.footprints[static_cast<std::size_t>(board.findFootprint(report.references[r]))];
    CHECK(laid.position.x - other.position.x == fromMm(4));
    CHECK(laid.group == report.group);
    for (const Pad& pad : other.pads) CHECK(padPosition(other, pad).x >= fromMm(30));

    // Onto a sheet of its own: LAMP is a net of that sheet, apart from the other one.
    Board apart = lamp.board;
    place.asSheet = true;
    report = io::insertBlock(apart, block, place, lamp.library);
    REQUIRE(apart.schematic.boxes.size() == 1);
    CHECK(apart.schematic.boxes[0].name == "Lamp");
    CHECK(apart.schematic.children[0].symbols.size() == 2);
    CHECK(netOf(apart, report.references[r], "2") != netOf(apart, r, "2"));
    CHECK(apart.tracks[1].net != apart.tracks[0].net);
    CHECK(connections(apart) <= connections(lamp.board) * 2 + 2);
    // Once more: another name for the sheet, further references.
    report = io::insertBlock(apart, block, place, lamp.library);
    CHECK(apart.schematic.boxes[1].name == "Lamp 2");
    CHECK(report.references[r] == "R3");
    // Written and read again it is the same.
    CHECK(io::writeBoard(io::readBoard(io::writeBoard(apart))) == io::writeBoard(apart));
}

TEST_CASE("Only what lies in the area goes into a block", "[blocks]") {
    Lamp lamp;
    const Schematic piece = io::cutPiece(lamp.board.schematic, {30 * g, 70 * g}, {50 * g, 90 * g});
    CHECK(piece.symbols.size() == 1);
    CHECK(piece.labels.size() == 2);
    const io::DesignBlock block = io::makeBlock(lamp.board, piece, "R", true);
    CHECK(block.board.footprints.size() == 1);
    CHECK(io::makeBlock(lamp.board, piece, "R", false).board.footprints.empty());
}

TEST_CASE("Pins and gates change places in the schematic and on the board", "[blocks][swap]") {
    Lamp lamp;
    Board& board = lamp.board;
    const std::string r = board.schematic.symbols[0].reference;
    const std::string one = netOf(board, r, "1"), two = netOf(board, r, "2");
    REQUIRE(one != two);
    swapPinsOf(board, r, "1", "2");
    CHECK(netOf(board, r, "1") == two);
    CHECK(netOf(board, r, "2") == one);
    // The schematic says the same: bringing the board in line with it changes nothing.
    Board again = board;
    io::applyNetlist(again, io::schematicNetlist(again.schematic), lamp.library);
    CHECK(netOf(again, r, "1") == two);
    CHECK(netOf(again, r, "2") == one);
    CHECK_THROWS(swapPinsOf(board, r, "1", "7"));
    CHECK_THROWS(swapPinsOf(board, "X9", "1", "2"));

    SymbolDef gate;
    gate.name = "GATE", gate.prefix = "U", gate.units = 3;
    for (int unit = 1; unit <= 2; ++unit) {
        gate.pins.push_back({std::to_string(unit * 2 - 1), "A", {0, 0}, 0, g, false, PinType::Input, unit});
        gate.pins.push_back({std::to_string(unit * 2), "Y", {8 * g, 0}, 180, g, false, PinType::Output, unit});
    }
    gate.pins.push_back({"14", "VCC", {0, 0}, 0, g, false, PinType::PowerIn, 3});
    Board gates;
    for (int unit = 1; unit <= 3; ++unit) {
        SchSymbol symbol = makeSchSymbol(gates.schematic, gate, unit);
        symbol.reference = "U1", symbol.position = {0, unit * 20 * g};
        gates.schematic.symbols.push_back(symbol);
        gates.schematic.labels.push_back({"IN" + std::to_string(unit), symbol.position});
    }
    CHECK(sameUnits(gates.schematic, "U1", 1, 2));
    CHECK_FALSE(sameUnits(gates.schematic, "U1", 1, 3));
    CHECK_THROWS(swapUnitsOf(gates, "U1", 1, 3));
    swapUnitsOf(gates, "U1", 1, 2);
    std::map<std::string, SwapPin> pins;
    for (const SwapPin& pin : swapPins(gates.schematic, "U1")) pins[pin.number] = pin;
    CHECK(pins["1"].net == "IN2");
    CHECK(pins["3"].net == "IN1");
    CHECK(pins["1"].unit == 1);
    CHECK(pins["14"].net == "IN3");
}

TEST_CASE("A pin map sends pins to pads with other names", "[blocks][swap]") {
    CHECK(readPinMap("1=A1 2=[A2,A3] 3=-") == std::map<std::string, std::string>{{"1", "A1"}, {"2", "[A2,A3]"}, {"3", "-"}});
    CHECK(readPinMap(writePinMap({{"1", "2"}, {"2", "1"}, {"3", "3"}, {"4", "A,K"}})) == std::map<std::string, std::string>{{"1", "2"}, {"2", "1"}, {"4", "[A,K]"}});
    Lamp lamp;
    SchSymbol& r = lamp.board.schematic.symbols[0];
    const std::string one = netOf(lamp.board, r.reference, "1"), two = netOf(lamp.board, r.reference, "2");
    r.fields[kPinMapField] = "1=2 2=1";
    io::applyNetlist(lamp.board, io::schematicNetlist(lamp.board.schematic), lamp.library);
    CHECK(netOf(lamp.board, r.reference, "1") == two);
    CHECK(netOf(lamp.board, r.reference, "2") == one);
    // Swapped with the map in force, both stay in step.
    swapPinsOf(lamp.board, r.reference, "1", "2");
    CHECK(netOf(lamp.board, r.reference, "1") == one);
    io::applyNetlist(lamp.board, io::schematicNetlist(lamp.board.schematic), lamp.library);
    CHECK(netOf(lamp.board, r.reference, "1") == one);
}

TEST_CASE("The table of all parts lists them and changes many at once", "[blocks][table]") {
    CHECK(referenceBefore("R2", "R10"));
    CHECK(referenceBefore("C9", "R1"));
    CHECK(shortReferences({"R3", "R1", "R2", "R7", "C1", "C2"}) == "C1, C2, R1-R3, R7");
    Lamp lamp;
    Board& board = lamp.board;
    Footprint hole = test::testPoint("H1", 50, 50);
    board.footprints.push_back(hole);
    std::vector<PartRow> rows = partRows(board);
    REQUIRE(rows.size() == 3);
    CHECK(rows[1].reference == "H1");
    CHECK(rows[1].onBoardOnly);
    std::vector<PartChange> changes;
    for (const PartRow& row : rows) {
        PartChange change;
        change.reference = row.reference;
        change.fields["mpn"] = "X-" + row.reference;
        change.value = "new";
        changes.push_back(change);
    }
    CHECK(changeParts(board, changes) == 3);
    for (const PartRow& row : partRows(board)) {
        CHECK(row.value == "new");
        CHECK(row.fields.at("mpn") == "X-" + row.reference);
    }
    changes[0].fields["mpn"] = "";
    changeParts(board, {changes[0]});
    CHECK(partRows(board)[0].fields.count("mpn") == 0);
}
