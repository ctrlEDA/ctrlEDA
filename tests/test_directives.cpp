// What a schematic says of the board beside its circuit: net classes on wires, rule areas, classes of parts.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>
#include <string>

#include "ctrleda/core/CustomRules.h"
#include "ctrleda/core/Directives.h"
#include "ctrleda/core/SchCheck.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/KicadImport.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

SchSymbol part(const std::string& reference, double x, double y) {
    SchSymbol one;
    one.reference = reference, one.value = "10k", one.footprint = "R", one.symbol.name = "R", one.position = {fromMm(x), fromMm(y)};
    for (int k = 0; k < 2; ++k) {
        SymbolPin pin;
        pin.number = std::to_string(k + 1), pin.type = PinType::Passive, pin.at = {fromMm(k == 0 ? -5.08 : 5.08), 0};
        one.symbol.pins.push_back(pin);
    }
    return one;
}

// R1 - R2 - R3 in a row, the wires between them named A and B.
Board row() {
    Board board;
    board.name = "row";
    for (int i = 0; i < 3; ++i) board.schematic.symbols.push_back(part("R" + std::to_string(i + 1), 20 + 20 * i, 20));
    board.schematic.wires = {{{fromMm(25.08), fromMm(20)}, {fromMm(34.92), fromMm(20)}}, {{fromMm(45.08), fromMm(20)}, {fromMm(54.92), fromMm(20)}}};
    board.schematic.labels = {{"A", {fromMm(30), fromMm(20)}}, {"B", {fromMm(50), fromMm(20)}}};
    NetClass high;
    high.name = "HV", high.clearance = fromMm(2);
    board.rules.classes.push_back(high);
    return board;
}

SymbolGraphic area(double x1, double y1, double x2, double y2) {
    SymbolGraphic one;
    one.kind = SymbolGraphic::Kind::Rect, one.area = true, one.a = {fromMm(x1), fromMm(y1)}, one.b = {fromMm(x2), fromMm(y2)};
    return one;
}

std::map<std::string, Footprint> library() {
    Footprint r;
    r.name = "R";
    for (int k = 0; k < 2; ++k) {
        Pad pad;
        pad.name = std::to_string(k + 1), pad.width = pad.height = fromMm(1), pad.offset = {fromMm(2 * k), 0};
        r.pads.push_back(pad);
    }
    return {{"R", r}};
}

int count(const std::vector<SchProblem>& all, const std::string& type) {
    return static_cast<int>(std::count_if(all.begin(), all.end(), [&](const SchProblem& one) { return one.type == type; }));
}

}  // namespace

TEST_CASE("A net class written on a wire goes to its net on the board", "[directives]") {
    Board board = row();
    SchText said;
    said.text = "HV", said.at = {fromMm(32), fromMm(20)}, said.directive = true;
    board.schematic.texts.push_back(said);
    CHECK(directivesOf(board.schematic).netClasses == std::map<std::string, std::string>{{"A", "HV"}});
    io::applyNetlist(board, io::schematicNetlist(board.schematic), library());
    REQUIRE(board.classOf(board.findNet("A")) != nullptr);
    CHECK(board.clearanceOf(board.findNet("A")) == fromMm(2));
    CHECK(board.classOf(board.findNet("B")) == nullptr);
    const Board again = io::readBoard(io::writeBoard(board));
    CHECK(again.schematic.texts[0].directive);
    CHECK(again.nets[static_cast<std::size_t>(again.findNet("A"))].netClass == "HV");
    // Taken away on the sheet, it is taken away on the board.
    board.schematic.texts.clear();
    io::applyNetlist(board, io::schematicNetlist(board.schematic), library());
    CHECK(board.classOf(board.findNet("A")) == nullptr);
}

TEST_CASE("What is wrong with net classes on the sheet is found", "[directives]") {
    Board board = row();
    SchText said;
    said.text = "LV", said.at = {fromMm(32), fromMm(20)}, said.directive = true;
    board.schematic.texts = {said};
    CHECK(count(checkSchematicOf(board), "class_unknown") == 1);
    said.text = "HV", said.at = {fromMm(28), fromMm(20)};
    board.schematic.texts.push_back(said);
    CHECK(directivesOf(board.schematic).netClasses.at("A") == "LV, HV");
    io::applyNetlist(board, io::schematicNetlist(board.schematic), library());   // the board has only the second
    REQUIRE(board.classOf(board.findNet("A")) != nullptr);
    CHECK(board.classOf(board.findNet("A"))->name == "HV");
    NetClass low;
    low.name = "LV";
    board.rules.classes.insert(board.rules.classes.begin(), low);
    CHECK(board.classOf(board.findNet("A"))->name == "LV");
    CHECK(board.inClass(board.findNet("A"), "HV"));
    CHECK_FALSE(board.inClass(board.findNet("B"), "HV"));
    board.rules.classes.erase(board.rules.classes.begin());
    said.at = {fromMm(28), fromMm(40)};
    board.schematic.texts = {said};
    CHECK(count(checkSchematicOf(board), "directive_loose") == 1);
    CHECK(count(checkSchematicOf(board), "class_unknown") == 0);
}

TEST_CASE("A rule area gives its nets a class, its parts a class, and leaves them out", "[directives]") {
    Board board = row();
    SymbolGraphic one = area(30, 10, 60, 30);   // R2 and R3, both nets: A runs into it
    one.netClass = "HV", one.partClass = "POWER, HOT";
    board.schematic.drawings.push_back(one);
    SymbolGraphic other = area(55, 5, 70, 35);   // R3 alone
    other.notPlaced = true;
    board.schematic.drawings.push_back(other);
    board.schematic.symbols[0].fields[kPartClassField] = "COLD";
    const Directives says = directivesOf(board.schematic);
    CHECK(says.netClasses == std::map<std::string, std::string>{{"A", "HV"}, {"B", "HV"}});
    CHECK(says.partClasses.at("R1") == std::set<std::string>{"COLD"});
    CHECK(says.partClasses.at("R2") == std::set<std::string>{"HOT", "POWER"});
    CHECK(says.notPlaced == std::set<std::string>{"R3"});
    io::applyNetlist(board, io::schematicNetlist(board.schematic), library());
    CHECK(board.footprints[2].doNotPlace);
    CHECK(partClassesOf(board, 1) == std::set<std::string>{"HOT", "POWER"});
    const Board again = io::readBoard(io::writeBoard(board));
    CHECK(again.schematic.drawings[0].area);
    CHECK(again.schematic.drawings[0].partClass == "POWER, HOT");
    CHECK(again.schematic.drawings[1].notPlaced);
    CHECK(again.footprints[1].partClasses == board.footprints[1].partClasses);
}

TEST_CASE("An area around the box of a sheet speaks of the parts on that sheet", "[directives]") {
    Board board = row();
    SchSheetBox box;
    box.name = "below", box.position = {fromMm(100), fromMm(100)}, box.width = box.height = fromMm(20);
    board.schematic.children[static_cast<std::size_t>(board.schematic.addSheet(box))].symbols.push_back(part("R9", 20, 20));
    SymbolGraphic one = area(90, 90, 130, 130);
    one.partClass = "INSIDE";
    board.schematic.drawings.push_back(one);
    CHECK(directivesOf(board.schematic).partClasses == std::map<std::string, std::set<std::string>>{{"R9", {"INSIDE"}}});
}

TEST_CASE("A net class on a bus goes to the nets in it", "[directives]") {
    Board board = row();
    board.schematic.wires.push_back({{0, fromMm(50)}, {fromMm(50), fromMm(50)}, true});
    board.schematic.wires.push_back({{fromMm(50), fromMm(50)}, {fromMm(50), fromMm(80)}, true});
    board.schematic.labels.push_back({"{A C}", {fromMm(10), fromMm(50)}});
    SchText said;
    said.text = "HV", said.at = {fromMm(50), fromMm(70)}, said.directive = true;
    board.schematic.texts = {said};
    const Directives says = directivesOf(board.schematic);
    CHECK(says.netClasses == std::map<std::string, std::string>{{"A", "HV"}});
    CHECK(says.problems.empty());
}

TEST_CASE("Classes of parts by what is said of them, and rules that ask for them", "[directives]") {
    Board board = row();
    io::applyNetlist(board, io::schematicNetlist(board.schematic), library());
    board.footprints[0].fields["Tolerance"] = "1%", board.footprints[1].side = Side::Back, board.footprints[2].rotation = 90;
    board.rules.partClasses = {{"FIRST", "R1, R2", {}, {}, {}, {}, {}, {}}, {"BACK", {}, "R", "back", {}, {}, {}, {}}, {"TURNED", {}, {}, {}, "90", {}, {}, {}},
                               {"EXACT", {}, {}, {}, {}, {}, "Tolerance=1%", {}}, {"ASKED", {}, {}, {}, {}, {}, {}, "A.Reference == 'R3'"}};
    CHECK(partClassesOf(board, 0) == std::set<std::string>{"EXACT", "FIRST"});
    CHECK(partClassesOf(board, 1) == std::set<std::string>{"BACK", "FIRST"});
    CHECK(partClassesOf(board, 2) == std::set<std::string>{"ASKED", "TURNED"});
    CHECK(io::readBoard(io::writeBoard(board)).rules.partClasses == board.rules.partClasses);
    CHECK(partClassProblem({"X", {}, {}, {}, {}, {}, {}, "A.Reference =="}).starts_with("X: "));
    CHECK(partClassProblem(board.rules.partClasses[4]).empty());

    RuleItem item;
    item.kind = RuleItem::Kind::Footprint, item.index = 0;
    CHECK(CustomRules::holds(board, "A.hasComponentClass('FIRST')", item));
    CHECK(CustomRules::holds(board, "A.Component_Class == 'EXACT,FIRST'", item));
    CHECK_FALSE(CustomRules::holds(board, "A.hasComponentClass('BACK')", item));
    item.kind = RuleItem::Kind::Pad, item.padIndex = 0, item.index = 1;   // a pad asks its part
    CHECK(CustomRules::holds(board, "A.hasComponentClass('BACK')", item));

    board.rules.sheetsAreClasses = true;
    SchSheetBox box;
    box.name = "power", box.width = box.height = fromMm(20);
    board.schematic.children[static_cast<std::size_t>(board.schematic.addSheet(box))].symbols.push_back(board.schematic.symbols[2]);
    board.schematic.symbols.pop_back();
    CHECK(partClassesOf(board, 2).count("power") == 1);
}
