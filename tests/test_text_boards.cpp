// Boards of PADS, gEDA pcb and P-CAD saved as text: small ones written here by hand.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/KicadImport.h"
#include "ctrleda/io/TextBoards.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

const Footprint& part(const Board& board, const std::string& reference) {
    const auto found = std::find_if(board.footprints.begin(), board.footprints.end(), [&](const Footprint& f) { return f.reference == reference; });
    REQUIRE(found != board.footprints.end());
    return *found;
}
Point padAt(const Board& board, const std::string& reference, const std::string& pad) {
    const Footprint& f = part(board, reference);
    for (const Pad& p : f.pads) if (p.name == pad) return footprintPoint(f, p.offset);
    FAIL("no pad " + reference + "." + pad);
    return {};
}
int netOf(const Board& board, const std::string& reference, const std::string& pad) {
    for (const Pad& p : part(board, reference).pads) if (p.name == pad) return p.net;
    return -1;
}
void near(Point p, double x, double y) {
    CHECK(toMm(p.x) == Catch::Approx(x).margin(0.002));
    CHECK(toMm(p.y) == Catch::Approx(y).margin(0.002));
}
int found(const Board& board, const std::string& type) {
    const auto all = drc::check(board).violations;
    for (const auto& one : all) if (one.type == type) UNSCOPED_INFO(one.message);
    return static_cast<int>(std::count_if(all.begin(), all.end(), [&](const auto& one) { return one.type == type; }));
}
// A file cut off anywhere is refused or read as far as it goes; it never takes the board that is open with it.
template <typename Import>
void survivesCuts(const std::string& text, Import import) {
    for (std::size_t length = 0; length < text.size(); length += 7) {
        Board board;
        board.name = "kept";
        try {
            import(text.substr(0, length), board);
        } catch (const std::exception&) {
            CHECK(board.name == "kept");
            CHECK(board.footprints.empty());
        }
    }
}

const char* const kPads = R"(!PADS-POWERPCB-V9.5-METRIC! DESIGN DATABASE ASCII FILE 1.0
*PCB*        GENERAL PARAMETERS OF THE PCB DESIGN
UNITS        1
MAXIMUMLAYER 2
*REMARK* PIECETYPE CORNERS WIDTHHGHT LINESTYLE LEVEL [RESTRICTIONS]
*PARTDECAL*  ITEMS
TWO M 0 0 1 2 1 0 0
OPEN 2 0.2 1 26
-1 1
1 1
T-1 0 -1 0 1
T1 0 1 0 2
PAD 0 3
-2 0.8 RF 90 1.2 0
-1 0 R
0 0 R
POST M 0 0 0 1 1 0 0
T0 0 0 0 1
PAD 0 3
-2 2 S 1
-1 2 R
0 2 R
*PARTTYPE*   ITEMS
RES TWO RES 0 0 0 0 Y
LED TWO LED 0 0 2 0 Y
A K
PIN POST CON 0 0 0 0 Y
*VIA*  ITEMS
STANDARDVIA 0.3 3
-2 0.6 R
-1 0.6 R
0 0.6 R
*PART*       ITEMS
R1 RES 10 10 90 U N 0 -1 0 -1 1
VALUE 0 2 0 26 1.5 0.15 N CENTER DOWN
Regular <Romansim Stroke Font>
Ref.Des.
D1 LED 20 10 30 G M 0 -1 0 -1 0
J1 PIN 5 15 0 U N 0 -1 0 -1 0
*ROUTE*
*SIGNAL* A
R1.2 D1.A
10 11 1 0.25 0
15 11 2 0.25 0 STANDARDVIA
15 10 2 0.25 0
20.8660 9.5 65 0.25 0
*SIGNAL* GND
R1.1 J1.1
10 9 1 0.3 0
8 9 1 0.3 0
8 12 1 0.3 0 CW
5 12 1 0.3 0
5 15 65 0.3 0
*POUR*       POUR ITEMS
POR1 POUROUT 0 0 1 0 POR1 GND 0 0 1
POLY 5 0 0.2 2
1 1
29 1
29 19
1 19
1 1
VOID VOIDOUT 0 0 1 0 POR1
POLY 4 0 0.2 2
1 1
2 1
2 2
1 1
*LINES*      LINES ITEMS
B BOARD 0 0 1 0
CLOSED 5 0.1 1 0
0 0
30 0
30 20
0 20
0 0
H BOARD 25 15 1 0
CIRCLE 2 0.1 1 0
-1 0
1 0
K KEEPOUT 20 15 1 0
KPTCLS 4 0 1 1 VP
0 0
2 0
2 2
0 0
*TEXT*       FREE TEXT
3 3 0 29 2 0.2 M LEFT DOWN
Regular <Romansim Stroke Font>
BACK
*MISC*
CLEARANCE_RULE :
TRACK_TO_TRACK 0.15
SMD_TO_SMD 0.2
OUTLINE_TO_TRACK 0.3
*END*
)";

}  // namespace

TEST_CASE("A board of PADS comes over", "[textboards]") {
    Board board;
    io::KicadProjectReport report;
    io::importPadsBoard(kPads, board, &report);
    CHECK(board.copperLayers == 2);
    CHECK(board.outline.size() == 4);
    REQUIRE(board.cutouts.size() == 1);
    CHECK(board.rules.clearance == fromMm(0.15));
    CHECK(board.rules.edgeClearance == fromMm(0.3));
    REQUIRE(board.footprints.size() == 3);
    near(padAt(board, "R1", "1"), 10, 9);
    near(padAt(board, "R1", "2"), 10, 11);
    // On the back it is turned and then mirrored; its pins have names of their own.
    CHECK(part(board, "D1").side == Side::Back);
    CHECK(part(board, "D1").locked);
    near(padAt(board, "D1", "A"), 20.866, 9.5);
    near(padAt(board, "D1", "K"), 19.134, 10.5);
    CHECK(netOf(board, "D1", "A") == board.findNet("A"));
    CHECK(netOf(board, "R1", "1") == board.findNet("GND"));
    // A finger stands across: 1.2 long, 0.8 wide, turned by 90 degrees.
    const Pad& finger = part(board, "R1").pads[0];
    CHECK(finger.width == fromMm(1.2));
    CHECK(finger.height == fromMm(0.8));
    CHECK(finger.rotation == 90);
    const Pad& post = part(board, "J1").pads[0];
    CHECK(post.type == PadType::ThroughHole);
    CHECK(post.shape == PadShape::Rect);
    CHECK(post.drill == fromMm(1));
    REQUIRE(board.vias.size() == 1);
    CHECK(board.vias[0].drill == fromMm(0.3));
    REQUIRE(board.zones.size() == 1);
    CHECK(board.zones[0].layer == 1);
    CHECK(board.nets[static_cast<std::size_t>(board.zones[0].net)].name == "GND");
    REQUIRE(board.keepouts.size() == 1);
    CHECK_FALSE(board.keepouts[0].keepsTracks());
    CHECK(board.keepouts[0].keepsVias());
    CHECK(board.keepouts[0].parts);
    REQUIRE(board.drawings.size() == 1);
    CHECK(board.drawings[0].text == "BACK");
    CHECK(board.drawings[0].back);
    CHECK_FALSE(board.drawings[0].mirrored);
    // Everything that was joined is joined.
    CHECK(found(board, "unconnected") == 0);
    CHECK(found(board, "short") == 0);
    CHECK(report.footprints == 3);
    CHECK(report.vias == 1);
    survivesCuts(kPads, [](const std::string& text, Board& into) { io::importPadsBoard(text, into); });
}

TEST_CASE("A filled area of PADS over pads of two nets is left out, one over a single net gets it", "[textboards]") {
    std::string text = kPads;
    text.replace(text.find("K KEEPOUT"), 0, "C1 COPPER 0 0 1 2\nCOPCLS 5 0.1 1 1\n8 8\n12 8\n12 12\n8 12\n8 8\nC2 COPPER 0 0 1 0\nCOPCLS 5 0.1 1 1\n9.5 10.5\n10.5 10.5\n10.5 12\n9.5 12\n9.5 10.5\n");
    Board board;
    io::KicadProjectReport report;
    io::importPadsBoard(text, board, &report);
    REQUIRE(board.zones.size() == 2);   // the pour, and the small one
    CHECK(std::count_if(board.zones.begin(), board.zones.end(), [&](const Zone& zone) { return zone.solid && zone.net == board.findNet("A"); }) == 1);
    CHECK(std::any_of(report.notes.begin(), report.notes.end(), [](const std::string& note) { return note.rfind("Filled areas without a net", 0) == 0; }));
    CHECK(board.keepouts.size() == 1);
}

TEST_CASE("The units of PADS: its own small one, mils, and letters of another code page", "[textboards]") {
    const std::string body = "\n*PART*\nR\xC4 X 38100 76200 0 U N 0 -1 0 -1 0\n*LINES*\nB BOARD 0 0 1 0\nCLOSED 4 1 1 0\n0 0\n3810000 0\n3810000 3810000\n0 0\n*END*\n";
    Board basic, mils;
    io::importPadsBoard("!PADS-POWERPCB-V9.5-BASIC! X" + body, basic);
    CHECK(part(basic, "R\xC3\x84").position == Point{25'400, 50'800});
    io::importPadsBoard("!PADS-POWERPCB-V9.5-MILS! X\n*PART*\nR1 X 1 2 0 U N 0 -1 0 -1 0\n*LINES*\nB BOARD 0 0 1 0\nCLOSED 4 1 1 0\n0 0\n100 0\n100 100\n0 0\n*END*\n", mils);
    CHECK(part(mils, "R1").position == Point{25'400, 50'800});
    CHECK_THROWS_AS(io::importPadsBoard("something else", basic), std::runtime_error);
    CHECK(basic.footprints.size() == 1);
}

namespace {
const char* const kGeda = R"G(# release: pcb
FileVersion[20091103]
PCB["small" 100.00mil 100.00mil]
DRC[8.00mil 10.00mil 8.00mil 10.00mil 12.00mil 6.00mil]
Groups("1,c:2,s:3:4")
Styles["Signal,1000,3600,2000,1000"]
Symbol['(' 1200]
(
	SymbolLine[0 0 100 100 10]
)
Symbol['\' 1200]
(
)
Element["" "0805" "R1" "10k" 10.0000mm 10.0000mm 0.0000 0.0000 0 100 ""]
(
	Attribute("device" "RESISTOR")
	Pad[-1.0000mm -0.2000mm -1.0000mm 0.2000mm 0.8000mm 0.4000mm 0.9000mm "1" "1" "square"]
	Pad[1.0000mm -0.2000mm 1.0000mm 0.2000mm 0.8000mm 0.4000mm 0.9000mm "2" "2" "square"]
	ElementLine [-1.0000mm -1.0000mm 1.0000mm -1.0000mm 0.2000mm]
)
Element["onsolder" "SOT" "Q1" "BC" 20.0000mm 10.0000mm 0.0000 0.0000 0 100 ""]
(
	Pad[-1.0000mm 0.0000 -0.8000mm 0.0000 0.6000mm 0.4000mm 0.7000mm "B" "1" "onsolder"]
	Pad[1.0000mm 0.0000 0.8000mm 0.0000 0.6000mm 0.4000mm 0.7000mm "E" "2" "onsolder"]
)
Element["" "PIN" "J1" "" 5.0000mm 15.0000mm 0.0000 0.0000 0 100 ""]
(
	Pin[0.0000 0.0000 1.8000mm 0.4000mm 1.9000mm 1.0000mm "" "1" "square,thermal(1X)"]
)
Via[15.0000mm 10.0000mm 0.6000mm 0.4000mm 0.0000 0.3000mm "" ""]
Via[25.0000mm 15.0000mm 3.0000mm 0.4000mm 0.0000 3.0000mm "" "hole"]
Layer(1 "component")
(
	Line[11.0000mm 10.0000mm 15.0000mm 10.0000mm 0.2500mm 0.4000mm "clearline"]
	Line[9.0000mm 10.0000mm 5.0000mm 15.0000mm 0.2500mm 0.4000mm "clearline"]
)
Layer(2 "solder")
(
	Line[15.0000mm 10.0000mm 19.0000mm 10.0000mm 0.2500mm 0.4000mm "clearline"]
	Polygon("clearpoly")
	(
		[1.0000mm 1.0000mm] [29.0000mm 1.0000mm] [29.0000mm 19.0000mm] [1.0000mm 19.0000mm]
	)
)
Layer(3 "outline")
(
	Line[0.0000 0.0000 30.0000mm 0.0000 0.1000mm 0.0000 ""]
	Line[30.0000mm 0.0000 30.0000mm 20.0000mm 0.1000mm 0.0000 ""]
	Line[30.0000mm 20.0000mm 0.0000 20.0000mm 0.1000mm 0.0000 ""]
	Line[0.0000 20.0000mm 0.0000 0.0000 0.1000mm 0.0000 ""]
)
Layer(4 "GND")
(
)
Layer(5 "silk")
(
)
Layer(6 "silk")
(
	Text[2.0000mm 2.0000mm 0 100 "HELLO" ""]
)
NetList()
(
	Net("A" "(unknown)")
	(
		Connect("R1-2")
		Connect("Q1-B")
	)
	Net("GND" "(unknown)")
	(
		Connect("R1-1")
		Connect("J1-1")
	)
)
)G";
}  // namespace

TEST_CASE("A board of gEDA pcb comes over, the nets of its copper worked out", "[textboards]") {
    Board board;
    io::importGedaBoard(kGeda, board);
    CHECK(board.copperLayers == 2);   // the empty inner layer is not one
    CHECK(board.rules.clearance == 203'200);
    REQUIRE(board.outline.size() == 4);
    near(padAt(board, "R1", "2"), 11, 10);   // y runs up here
    CHECK(part(board, "Q1").side == Side::Back);
    near(padAt(board, "Q1", "1"), 19.1, 10);
    CHECK(netOf(board, "Q1", "1") == board.findNet("A"));   // the netlist calls the pin by its name
    CHECK(part(board, "R1").fields.at("device") == "RESISTOR");
    REQUIRE(board.vias.size() == 1);
    CHECK(board.vias[0].net == board.findNet("A"));
    REQUIRE(board.tracks.size() == 3);
    CHECK(board.tracks[1].net == board.findNet("GND"));
    REQUIRE(board.zones.size() == 1);
    CHECK(board.zones[0].net == board.findNet("GND"));   // by the pin that is joined to it
    REQUIRE(board.drawings.size() == 1);
    CHECK_FALSE(board.drawings[0].back);
    CHECK(std::any_of(board.footprints.begin(), board.footprints.end(), [](const Footprint& f) { return f.name == "Hole"; }));
    CHECK(found(board, "unconnected") == 0);
    CHECK(found(board, "short") == 0);
    survivesCuts(kGeda, [](const std::string& text, Board& into) { io::importGedaBoard(text, into); });
}

namespace {
const char* const kPcad = R"X(ACCEL_ASCII "small.pcb"
(asciiHeader (asciiVersion 3 0) (fileUnits mm))
(library "Library_1"
  (padStyleDef "SMD" (holeDiam 0) (StartRange 1) (EndRange 2)
    (padShape (layerNumRef 1) (padShapeType Rect) (shapeWidth 0.8) (shapeHeight 1.2))
    (padShape (layerNumRef 2) (padShapeType Ellipse) (shapeWidth 0) (shapeHeight 0)))
  (padStyleDef "THT" (holeDiam 1) (StartRange 1) (EndRange 2)
    (padShape (layerNumRef 1) (padShapeType Ellipse) (shapeWidth 1.8) (shapeHeight 1.8))
    (padShape (layerNumRef 2) (padShapeType Ellipse) (shapeWidth 1.8) (shapeHeight 1.8)))
  (viaStyleDef "V" (holeDiam 0.3) (viaShape (layerNumRef 1) (viaShapeType Ellipse) (shapeWidth 0.6) (shapeHeight 0.6)))
  (textStyleDef "T" (font (fontType Stroke) (fontHeight 2) (strokeWidth 0.2)))
  (patternDefExtended "TWO_1" (originalName "TWO") (patternGraphicsNameRef "Primary")
    (patternGraphicsDef (patternGraphicsNameDef "Primary")
      (multiLayer
        (pad (padNum 1) (padStyleRef "SMD") (pt -1 0) (defaultPinDes "1"))
        (pad (padNum 2) (padStyleRef "SMD") (pt 1 0) (defaultPinDes "2")))
      (layerContents (layerNumRef 6) (line (pt -1 1) (pt 1 1) (width 0.2)))))
  (patternDef "PIN" (originalName "PIN") (multiLayer (pad (padNum 1) (padStyleRef "THT") (pt 0 0))))
  (compDef "DIODE" (attachedPattern (patternName "TWO") (padPinMap (padNum 1) (compPinRef "A") (padNum 2) (compPinRef "K")))))
(netlist "N"
  (compInst "R1" (compRef "RES") (compValue "10k") (patternName "TWO"))
  (compInst "D1" (compRef "DIODE") (patternName "TWO"))
  (net "A" (node "R1" "2") (node "D1" "A"))
  (net "GND" (node "R1" "1") (node "J1" "1")))
(pcbDesign "D"
  (layerDef "TOP" (layerNum 1) (layerType Signal))
  (layerDef "BOTTOM" (layerNum 2) (layerType Signal))
  (layerDef "BOARD" (layerNum 3) (layerType NonSignal))
  (layerDef "MID" (layerNum 12) (layerType Plane) (netNameRef "GND"))
  (multiLayer
    (pattern (patternRef "TWO_1") (refDesRef "R1") (pt 10 10) (rotation 90) (patternGraphicsNameRef "Primary")
      (patternGraphicsRef (patternGraphicsNameRef "Primary") (attr "RefDes" "R1" (pt 0 2) (isVisible True) (justify Center) (textStyleRef "T"))))
    (pattern (patternRef "TWO_1") (refDesRef "D1") (pt 20 10) (isFlipped True))
    (pattern (patternRef "PIN") (refDesRef "J1") (pt 5 15))
    (via (viaStyleRef "V") (pt 15 10) (netNameRef "A")))
  (layerContents (layerNumRef 1)
    (line (pt 10 11) (pt 15 10) (width 0.25) (netNameRef "A"))
    (line (pt 10 9) (pt 5 9) (width 0.25) (netNameRef "GND"))
    (arc (pt 5 12) (radius 3) (startAngle 270) (sweepAngle -180) (width 0.25) (netNameRef "GND")))
  (layerContents (layerNumRef 2)
    (line (pt 15 10) (pt 21 12) (width 250 um) (netNameRef "A")) (line (pt 21 12) (pt 21 10) (width 250 um) (netNameRef "A"))
    (copperPour95 (netNameRef "GND") (width 0.2) (pourSpacing 0.4) (thermalWidth 0.35) (pcbPoly (pt 1 1) (pt 29 1) (pt 29 19) (pt 1 19))))
  (layerContents (layerNumRef 3)
    (line (pt 0 0) (pt 30 0) (width 0.1)) (line (pt 30 0) (pt 30 20) (width 0.1)) (line (pt 30 20) (pt 0 20) (width 0.1)) (line (pt 0 20) (pt 0 0) (width 0.1)))
  (layerContents (layerNumRef 6) (text (pt 3 3) "HELLO" (textStyleRef "T"))))
)X";
}  // namespace

TEST_CASE("A board of P-CAD comes over", "[textboards]") {
    Board board;
    io::importPcadBoard(kPcad, board);
    CHECK(board.copperLayers == 3);
    CHECK(board.outline.size() == 4);
    near(padAt(board, "R1", "2"), 10, 11);
    CHECK(part(board, "R1").value == "10k");
    CHECK(part(board, "R1").name == "TWO");
    CHECK(part(board, "D1").side == Side::Back);
    near(padAt(board, "D1", "A"), 21, 10);
    CHECK(netOf(board, "D1", "A") == board.findNet("A"));
    REQUIRE(board.vias.size() == 1);
    CHECK(board.vias[0].diameter == fromMm(0.6));
    REQUIRE(board.zones.size() == 2);
    CHECK(std::any_of(board.zones.begin(), board.zones.end(), [](const Zone& zone) { return zone.layer == 1 && zone.outline.empty(); }));   // the plane
    CHECK(std::any_of(board.zones.begin(), board.zones.end(), [](const Zone& zone) { return zone.layer == 2 && zone.clearance == fromMm(0.4) && zone.spokeWidth == fromMm(0.35); }));
    CHECK(std::any_of(board.tracks.begin(), board.tracks.end(), [](const Track& t) { return t.width == fromMm(0.25) && t.layer == 2; }));
    REQUIRE(board.drawings.size() == 1);
    CHECK(found(board, "unconnected") == 0);
    CHECK(found(board, "short") == 0);
    survivesCuts(kPcad, [](const std::string& text, Board& into) { io::importPcadBoard(text, into); });
}

TEST_CASE("Which program a board saved as text is of", "[textboards]") {
    CHECK(io::isTextBoard(kPads));
    CHECK(io::isTextBoard(kGeda));
    CHECK(io::isTextBoard(kPcad));
    CHECK_FALSE(io::isTextBoard("(kicad_pcb (version 20240108))"));
    CHECK_FALSE(io::isTextBoard("-----BEGIN PGP PUBLIC KEY BLOCK-----"));
}
