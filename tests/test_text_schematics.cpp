// Schematics of gEDA, P-CAD and PADS Logic saved as text: small ones written here by hand.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/KicadImport.h"
#include "ctrleda/io/TextBoards.h"
#include "ctrleda/io/TextSchematics.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

struct Folder {
    std::filesystem::path at = std::filesystem::temp_directory_path() / ("ctrleda-text-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    Folder() { std::filesystem::create_directories(at); }
    ~Folder() { std::error_code gone; std::filesystem::remove_all(at, gone); }
    std::string write(const std::string& name, const std::string& text) const {
        std::filesystem::create_directories((at / name).parent_path());
        std::ofstream(at / name, std::ios::binary) << text;
        return (at / name).string();
    }
};

// What each net joins: "R1.2 C1.1", by the name of the net.
std::map<std::string, std::string> netsOf(const Schematic& schematic) {
    std::map<std::string, std::string> all;
    for (const SchNet& net : findSchematicNets(schematic).nets) {
        std::set<std::string> pins;
        for (const auto& pin : net.pins) for (const std::string& number : expandPinNumber(pin.second)) pins.insert(pin.first + "." + number);
        std::string joined;
        for (const std::string& pin : pins) joined += (joined.empty() ? "" : " ") + pin;
        all[net.name] = joined;
    }
    return all;
}
SchSymbol symbolOf(const Schematic& schematic, const std::string& reference, int unit = 0) {
    for (const SchSymbol& one : schematic.symbols) if (one.reference == reference && (unit == 0 || one.unit == unit)) return one;
    FAIL("no part " + reference);
    return {};
}
bool says(const io::KicadProjectReport& report, const std::string& start) {
    return std::any_of(report.notes.begin(), report.notes.end(), [&](const std::string& note) { return note.rfind(start, 0) == 0; });
}
template <typename Import>
void survivesCuts(const std::string& text, Import import) {
    for (std::size_t length = 0; length < text.size(); length += 5) {
        try {
            import(text.substr(0, length));
        } catch (const std::runtime_error&) {
        }
    }
    SUCCEED();
}

const char* const kPads = R"(*PADS-LOGIC-V9.0* DESIGN EXPORT FILE FROM PADS LOGIC VVX.0
*SCH*        GENERAL PARAMETERS OF THE SCHEMATIC DESIGN
UNITS        0
SHEET SIZE   A

*SHT*   1 Main -1 $$$NONE
*CAE*        GENERAL PARAMETERS FOR THE SHEET

*TEXT*       FREE TEXT
1000 1000 0 0 100 10 0 "Regular Arial"
a word on the sheet

*CAEDECAL*  ITEMS

RES              32000 32000 100 10 100 10 4 1 0 2 0 0
TIMESTAMP 2015.01.26.20.32.23
"Default Font"
"Default Font"
300 100 0 4 100 10 "Default Font"
REF-DES
300 200 0 4 100 10 "Default Font"
PART-TYPE
300 -100 0 6 100 10 "Default Font"
VALUE
300 -200 0 6 100 10 "Default Font"
*
CLOSED 5   10  255
100   -50
500   -50
500   50
100   50
100   -50
T0     0     0 0 0 0 0 0 0 0 8 PINSHORT
P-80 -30 0 1 -70 10 0 1 0
T600   0     0 1 0 0 0 0 0 0 8 PINSHORT
P-90 -20 0 1 -70 10 0 1 0

GND              32000 32000 100 10 100 10 4 1 0 1 0 0
TIMESTAMP 2015.01.26.20.32.23
"Default Font"
"Default Font"
0 0 0 0 100 10 "Default Font"
REF-DES
0 0 0 0 100 10 "Default Font"
PART-TYPE
0 0 0 0 100 10 "Default Font"
*
0 0 0 0 100 10 "Default Font"
*
OPEN   2   10  255
-50   -100
50    -100
T0     0     90 0 0 0 0 0 0 0 8 PINSHORT
P0 0 0 0 0 0 0 0 0

*PARTTYPE*   ITEMS

RESISTOR RES  1   0   0     0
TIMESTAMP 2015.01.26.20.32.23
GATE 1 2 0
RES
1 0 U
2 0 U

FAT RES  1   0   0     0
TIMESTAMP 2015.01.26.20.32.23
GATE 1 2 0
RES
123 0 U
4 0 U

$GND_SYMS UND  0   0   2     0
TIMESTAMP 1999.03.30.22.52.06
GND 1
GND G GND

*PART*       ITEMS

R1           RESISTOR     1000   5000    0 0 100 10 100 10 4 1 2 0 0 0
"Default Font"
"Default Font"
300 100 0 4 100 10 0 "Default Font"
REF-DES
300 200 0 4 100 10 0 "Default Font"
PART-TYPE
300 -100 0 6 100 10 0 "Default Font"
VALUE
300 -200 0 6 100 10 0 "Default Font"
*
"Value" 10k
0 0 0 0 0
1 0 0 0 0

R2           RESISTOR     2000   5000    0 0 100 10 100 10 4 1 2 0 0 0
"Default Font"
"Default Font"
300 100 0 4 100 10 0 "Default Font"
REF-DES
300 200 0 4 100 10 0 "Default Font"
PART-TYPE
300 -100 0 6 100 10 0 "Default Font"
VALUE
300 -200 0 6 100 10 0 "Default Font"
*
"Value" 22k
0 0 0 0 0
1 0 0 0 0

Q1           FAT          1000   3000    0 0 100 10 100 10 4 0 2 0 0 0
"Default Font"
"Default Font"
300 100 0 4 100 10 0 "Default Font"
REF-DES
300 200 0 4 100 10 0 "Default Font"
PART-TYPE
300 -100 0 6 100 10 0 "Default Font"
VALUE
300 -200 0 6 100 10 0 "Default Font"
*
0 0 0 0 0
1 0 0 0 0

*OFFPAGE REFS*

@@@O0    GND $GND_SYMS 3000   4000   0 0 0

*TIEDOTS*

*CONNECTION*

*SIGNAL* MID 0 0
R1.2         R2.1         2 0
1600   5000
2000   5000

*SIGNAL* GND 0 0
R2.2         @@@O0        3 0
2600   5000
3000   5000
3000   4000
Q1.4         @@@O0        3 0
1600   3000
3000   3000
3000   4000

*SIGNAL* IN 0 0
Q1.1,2,3     R1.1         4 0
1000   3000
800    3000
800    5000
1000   5000

*END*     OF ASCII OUTPUT FILE
)";

const char* const kPcad = R"P(ACCEL_ASCII "small.sch"

(asciiHeader (asciiVersion 3 0) (fileUnits mil))
(library "Lib"
  (textStyleDef "(Default)" (font (fontType Stroke) (fontHeight 100.0) (strokeWidth 10.0)))
  (symbolDef "GATE_1" (originalName "GATE")
    (pin (pinNum 1) (pt 0.0 0.0) (rotation 180.0) (pinLength 200.0) (pinDisplay (dispPinName True)) (pinName (text (pt 50.0 0.0) "A" (textStyleRef "(Default)"))) (defaultPinDes "1"))
    (pin (pinNum 2) (pt 600.0 0.0) (pinLength 200.0) (pinDisplay (dispPinName True)) (pinName (text (pt 550.0 0.0) "Y" (textStyleRef "(Default)"))) (defaultPinDes "2"))
    (line (pt 0.0 -200.0) (pt 600.0 -200.0) (width 10.0)) (line (pt 600.0 -200.0) (pt 600.0 200.0) (width 10.0))
    (line (pt 600.0 200.0) (pt 0.0 200.0) (width 10.0)) (line (pt 0.0 200.0) (pt 0.0 -200.0) (width 10.0)))
  (compDef "GATE" (originalName "GATE")
    (compHeader (numPins 4) (numParts 2) (refDesPrefix "U"))
    (compPin "1" (pinName "A") (partNum 1) (symPinNum 1) (pinType Input)) (compPin "2" (pinName "Y") (partNum 1) (symPinNum 2) (pinType Output))
    (compPin "3" (pinName "A") (partNum 2) (symPinNum 1) (pinType Input)) (compPin "4" (pinName "Y") (partNum 2) (symPinNum 2) (pinType Output))
    (attachedSymbol (partNum 1) (altType Normal) (symbolName "GATE_1")) (attachedSymbol (partNum 2) (altType Normal) (symbolName "GATE_1"))
    (attachedPattern (patternNum 1) (patternName "DIP4")))
)
(netlist "Nets"
  (compInst "U1" (compRef "GATE") (originalName "GATE") (compValue "74HC04") (patternName "DIP4"))
  (net "MID" (node "U1" "2") (node "U1" "3"))
  (net "IN" (node "U1" "1"))
)
(schematicDesign "Design"
  (schDesignHeader (workspaceSize 17000.0 11000.0))
  (sheet "Main" (sheetNum 1)
    (wire (line (pt 2800.0 5000.0) (pt 3800.0 5000.0) (width 10.0) (netNameRef "MID")) (dispName True) (text (pt 3000.0 5050.0) "MID" (textStyleRef "(Default)")))
    (wire (line (pt 1000.0 5000.0) (pt 1800.0 5000.0) (width 10.0) (netNameRef "IN")))
    (port (pt 1000.0 5000.0) (portType LeftAngle_Sgl_Horz) (portPinLength PortPinShort) (netNameRef "IN"))
    (symbol (symbolRef "GATE_1") (refDesRef "U1") (partNum 1) (pt 2000.0 5000.0))
    (symbol (symbolRef "GATE_1") (refDesRef "U1") (partNum 2) (pt 4000.0 5000.0))
    (text (pt 1000.0 9000.0) "A note" (textStyleRef "(Default)")))
)
)P";

// Two resistors and a capacitor to ground, out of the standard symbols.
const char* const kGeda = R"(v 20130925 2
C 40000 40000 1 0 0 resistor-1.sym
{
T 40300 40400 5 10 0 0 0 0 1
device=RESISTOR
T 40200 40300 5 10 1 1 0 0 1
refdes=R1
T 40200 39800 5 10 1 1 0 0 1
value=10k
T 40000 40000 5 10 0 0 0 0 1
footprint=0805
}
C 42000 40000 1 0 0 resistor-1.sym
{
T 42200 40300 5 10 1 1 0 0 1
refdes=R2
T 42200 39800 5 10 1 1 0 0 1
value=22k
}
N 40900 40100 42000 40100 4
{
T 41200 40200 5 10 1 1 0 0 1
netname=MID
}
C 43200 39000 1 0 0 gnd-1.sym
N 42900 40100 43300 40100 4
N 43300 40100 43300 39300 4
T 40000 42000 9 10 1 0 0 0 1
two resistors
)";

}  // namespace

TEST_CASE("A schematic of PADS Logic: parts, values, a supply, and one pin that stands for several", "[textschematics]") {
    REQUIRE(io::isPadsSchematic(kPads));
    io::KicadProjectReport report;
    const Schematic read = io::importPadsSchematic(kPads, &report);
    CHECK(read.children.empty());
    CHECK(symbolOf(read, "R1").value == "10k");
    CHECK(symbolOf(read, "R2").value == "22k");
    const auto nets = netsOf(read);
    CHECK(nets.at("MID") == "R1.2 R2.1");
    CHECK(nets.at("GND") == "Q1.4 R2.2");
    CHECK(nets.at("IN") == "Q1.1 Q1.2 Q1.3 R1.1");
    CHECK_FALSE(says(report, "Nets of the drawing"));
    std::string old = kPads;   // as it called itself before
    old.replace(0, 17, "*PADS-POWERLOGIC-V5.2*");
    CHECK(netsOf(io::importPadsSchematic(old)) == nets);
    CHECK_THROWS_AS(io::importPadsSchematic("something else"), std::runtime_error);
    survivesCuts(kPads, [](const std::string& text) { io::importPadsSchematic(text); });
}

TEST_CASE("A schematic of PADS whose list of pins says something else is told", "[textschematics]") {
    std::string text = kPads;
    text.replace(text.find("R2.1         2 0\n1600   5000\n2000   5000"), 39, "R2.1         2 0\n1600   5000\n1900   5000");
    io::KicadProjectReport report;
    io::importPadsSchematic(text, &report);
    CHECK(says(report, "Nets of the drawing that are not the same as in the netlist of the file, 1 of 3: MID"));
}

TEST_CASE("A schematic of P-CAD: two gates of one part, nets by name", "[textschematics]") {
    REQUIRE(io::isPcadSchematic(kPcad));
    io::KicadProjectReport report;
    const Schematic read = io::importPcadSchematic(kPcad, &report);
    CHECK(symbolOf(read, "U1", 1).value == "74HC04");
    CHECK(symbolOf(read, "U1", 2).value == "74HC04");
    const auto nets = netsOf(read);
    CHECK(nets.at("MID") == "U1.2 U1.3");
    CHECK(nets.at("IN") == "U1.1");
    CHECK_FALSE(says(report, "Nets of the drawing"));
    survivesCuts(kPcad, [](const std::string& text) { io::importPcadSchematic(text); });
}

TEST_CASE("A schematic of gEDA with the standard symbols", "[textschematics]") {
    const Folder folder;
    io::KicadProjectReport report;
    const Schematic read = io::importGedaSchematic(folder.write("two.sch", kGeda), &report);
    CHECK(symbolOf(read, "R1").value == "10k");
    CHECK(symbolOf(read, "R1").footprint == "0805");
    const auto nets = netsOf(read);
    CHECK(nets.at("MID") == "R1.2 R2.1");
    CHECK(nets.at("GND") == "R2.2");
    CHECK_FALSE(says(report, "These symbols were not found"));

    // A symbol nobody has is named, the rest is there.
    std::string odd = kGeda;
    odd.replace(odd.rfind("resistor-1.sym"), 14, "made-up-9.sym");
    io::KicadProjectReport second;
    CHECK(symbolOf(io::importGedaSchematic(folder.write("odd.sch", odd), &second), "R1").symbol.pins.size() == 2);
    CHECK(says(second, "These symbols were not found and their parts came over without pins: made-up-9."));
    // One in a folder "sym" beside it is found.
    folder.write("sym/made-up-9.sym", "v 20130925 2\nP 0 100 200 100 1 0 0\n{\nT 100 100 5 10 0 1 0 0 1\npinnumber=1\nT 100 100 5 10 0 1 0 0 1\npinseq=1\n}\nB 200 0 400 200 3 0 0 0 -1 -1 0 -1 -1 -1 -1 -1\n");
    io::KicadProjectReport third;
    CHECK(symbolOf(io::importGedaSchematic(folder.write("odd.sch", odd), &third), "R2").symbol.pins.size() == 1);
    CHECK_FALSE(says(third, "These symbols were not found"));
    survivesCuts(kGeda, [&](const std::string& text) { io::importGedaSchematic(folder.write("cut.sch", text)); });
}

TEST_CASE("A block of gEDA that names another sheet becomes a sheet box", "[textschematics]") {
    const Folder folder;
    folder.write("amp.sym", "v 20130925 2\nB 300 0 600 400 3 0 0 0 -1 -1 0 -1 -1 -1 -1 -1\nP 0 200 300 200 1 0 0\n{\nT 100 250 5 8 1 1 0 0 1\npinnumber=1\nT 100 250 5 8 0 1 0 0 1\npinseq=1\nT 350 200 9 8 1 1 0 0 1\npinlabel=IN\n}\nT 300 500 8 10 1 1 0 0 1\nrefdes=X?\nT 0 0 8 10 0 0 0 0 1\nsource=amp.sch\n");
    folder.write("amp.sch", std::string(kGeda) + "C 38000 40000 1 0 0 input-1.sym\n{\nT 38000 40300 5 10 1 1 0 0 1\nrefdes=IN\n}\nN 38800 40100 40000 40100 4\n");
    const std::string top = folder.write("top.sch", "v 20130925 2\nC 40000 40000 1 0 0 amp.sym\n{\nT 40300 40500 5 10 1 1 0 0 1\nrefdes=X1\n}\nC 38000 40100 1 0 0 resistor-1.sym\n{\nT 38200 40400 5 10 1 1 0 0 1\nrefdes=R9\n}\nN 38900 40200 40000 40200 4\n");
    const Schematic read = io::importGedaSchematic(top);
    REQUIRE(read.children.size() == 1);
    const auto nets = netsOf(read);
    CHECK(std::any_of(nets.begin(), nets.end(), [](const auto& net) { return net.second.find("R9.2") != std::string::npos && net.second.find("R1.1") != std::string::npos; }));

    // A sheet that holds itself ends.
    folder.write("amp.sch", "v 20130925 2\nC 40000 40000 1 0 0 amp.sym\n{\nT 40300 40500 5 10 1 1 0 0 1\nrefdes=X1\n}\n");
    io::KicadProjectReport report;
    io::importGedaSchematic(top, &report);
    CHECK(says(report, "A sheet that holds itself was left out"));
}

TEST_CASE("A board and the schematic of the same name beside it come as one project", "[textschematics]") {
    const Folder folder;
    const std::string sheet = folder.write("job.sch", kGeda);
    const std::string board = folder.write("job.pcb", "FileVersion[20070407]\nPCB[\"\" 100000 100000]\n");
    for (const std::string& path : {sheet, board}) {
        const Board read = io::importTextBoard(path);
        CHECK(read.name == "job");
        CHECK(netsOf(read.schematic).at("MID") == "R1.2 R2.1");
        CHECK_FALSE(read.outline.empty());
    }
    const Board alone = io::importTextBoard(folder.write("other.txt", kPads));
    CHECK(netsOf(alone.schematic).at("MID") == "R1.2 R2.1");
    CHECK_THROWS_AS(io::importTextBoard(folder.write("letter.txt", "Dear all,")), std::runtime_error);
}
