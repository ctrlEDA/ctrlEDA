// Ellipses: kept as polygons that can be told again, parts of them as arcs; and the polar grid.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>

#include "ctrleda/core/BoardShape.h"
#include "ctrleda/core/Ellipse.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/KicadImport.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {
// How far a point lies from the curve, about: 0 on it.
double off(const Ellipse& e, Vec2 p) {
    const double t = -e.angle * 3.14159265358979323846 / 180, dx = p.x - static_cast<double>(e.centre.x), dy = p.y - static_cast<double>(e.centre.y);
    const double x = (dx * std::cos(t) - dy * std::sin(t)) / e.along, y = (dx * std::sin(t) + dy * std::cos(t)) / e.across;
    return std::abs(std::hypot(x, y) - 1) * std::min(e.along, e.across);
}
}  // namespace

TEST_CASE("An ellipse is told from its corners, wherever it was moved, turned or mirrored", "[ellipse]") {
    for (const double across : {4e6, 1e6, 6e6}) {
        for (const double angle : {0.0, 30.0, 90.0, 137.5}) {
            const Ellipse ellipse{{10'000'000, -3'000'000}, 6e6, across, angle};
            std::vector<Point> ring = ellipseOutline(ellipse);
            REQUIRE(ring.size() >= 48);
            CHECK(ring.front() == ellipse.at(0));
            // A chord leaves the curve by five micrometres at most.
            for (std::size_t i = 0; i < ring.size(); ++i) {
                const Point a = ring[i], b = ring[(i + 1) % ring.size()];
                const Ellipse grown{ellipse.centre, ellipse.along, ellipse.across, ellipse.angle};
                CHECK(off(grown, {static_cast<double>(a.x + b.x) / 2, static_cast<double>(a.y + b.y) / 2}) < 5'100);
            }
            for (int step = 0; step < 4; ++step) {
                for (Point& p : ring) p = step == 0 ? p : step == 1 ? Point{p.x + 777, p.y - 5'000'123} : step == 2 ? Point{-p.y, p.x} : Point{-p.x, p.y};
                const auto told = ellipseOf(ring);
                REQUIRE(told);
                CHECK(told->along == Catch::Approx(6e6).margin(5));
                CHECK(told->across == Catch::Approx(across).margin(5));
                if (step == 0) {
                    CHECK(told->centre == ellipse.centre);
                    if (across < 6e6) CHECK(told->angle == Catch::Approx(angle).margin(0.001));
                }
                for (Point p : ring) CHECK(off(*told, toVec(p)) < 60);
            }
        }
    }
    CHECK(ellipseOutline({{}, 0, 1e6, 0}).empty());
    CHECK_FALSE(ellipseOf(rectangleOutline({0, 0}, {10'000'000, 5'000'000}, 1'000'000)));
    std::vector<Point> dented = ellipseOutline({{}, 6e6, 3e6, 0});
    dented[5].x += 10'000;
    CHECK_FALSE(ellipseOf(dented));
}

TEST_CASE("A part of an ellipse is a row of arcs that stays on it", "[ellipse]") {
    const Ellipse ellipse{{1'000'000, 2'000'000}, 8e6, 2e6, 20};
    const std::vector<EllipsePiece> pieces = ellipseArcs(ellipse, 300, 60);   // over 0: 120 degrees
    REQUIRE(pieces.size() > 4);
    CHECK(pieces.front().a == ellipse.at(300));
    CHECK(pieces.back().b == ellipse.at(60));
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        if (i > 0) CHECK(pieces[i].a == pieces[i - 1].b);
        for (Point p : arcPoints(pieces[i].a, pieces[i].b, pieces[i].bow)) CHECK(off(ellipse, toVec(p)) < 15'000);
    }
    const std::vector<EllipsePiece> whole = ellipseArcs(ellipse, 0, 360);
    CHECK(whole.front().a == whole.back().b);
}

TEST_CASE("The polar grid has rings and rays round its origin", "[ellipse]") {
    const Point origin{1'000'000, 1'000'000};
    CHECK(onPolarGrid({6'100'000, 1'200'000}, origin, 1'000'000, 15) == Point{6'000'000, 1'000'000});
    CHECK(onPolarGrid({1'100'000, 4'900'000}, origin, 1'000'000, 15) == Point{1'000'000, 5'000'000});
    const Point slanted = onPolarGrid({5'000'000, 5'200'000}, origin, 1'000'000, 45);
    CHECK(slanted.x == slanted.y);
    CHECK(std::hypot(static_cast<double>(slanted.x - origin.x), static_cast<double>(slanted.y - origin.y)) == Catch::Approx(6e6).margin(2));
    CHECK(onPolarGrid({1'300'000, 1'300'000}, origin, 1'000'000, 15) == origin);
    CHECK(onPolarGrid({123, 456}, origin, 0, 15) == Point{123, 456});
}

TEST_CASE("The ellipses of KiCad 11 come over: on the board, on its edge, in footprints, sheets and symbols", "[ellipse][kicad]") {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "ctrleda-ellipse";
    fs::remove_all(folder);
    fs::create_directories(folder);
    std::ofstream(folder / "e.kicad_pcb") << R"((kicad_pcb (version 20261130) (generator "pcbnew")
      (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (5 "F.SilkS" user) (25 "Edge.Cuts" user))
      (footprint "X" (layer "F.Cu") (at 40 30) (property "Reference" "U1" (at 0 0 0) (layer "F.SilkS"))
        (fp_ellipse (center 1 2) (major_radius 3) (minor_radius 1) (rotation_angle 30) (stroke (width 0.1) (type solid)) (fill no) (layer "F.SilkS")))
      (gr_ellipse (center 40 30) (major_radius 30) (minor_radius 20) (rotation_angle 0) (stroke (width 0.1) (type solid)) (fill no) (layer "Edge.Cuts") (uuid "a"))
      (gr_ellipse (center 30 25) (major_radius 4) (minor_radius 2) (rotation_angle 30) (stroke (width 0.2) (type solid)) (fill yes) (layer "F.SilkS") (uuid "b"))
      (gr_ellipse_arc (center 50 40) (major_radius 5) (minor_radius 2) (rotation_angle 0) (start_angle 0) (end_angle 90) (stroke (width 0.2) (type solid)) (layer "F.SilkS") (uuid "c"))))";
    std::ofstream(folder / "e.kicad_sch") << R"((kicad_sch (version 20261130) (generator "eeschema") (uuid "r") (paper "A4")
      (lib_symbols (symbol "L:E" (property "Reference" "U" (at 0 0 0)) (symbol "E_1_1"
        (ellipse (center 1 2) (major_radius 4) (minor_radius 2) (rotation_angle 30) (stroke (width 0.254) (type default)) (fill (type none)))
        (pin passive line (at -5.08 0 0) (length 2.54) (name "A") (number "1")))))
      (ellipse (center 100 50) (major_radius 10) (minor_radius 5) (rotation_angle 0) (stroke (width 0) (type solid)) (fill (type none)) (uuid "s"))
      (ellipse_arc (center 100 80) (major_radius 10) (minor_radius 5) (rotation_angle 0) (start_angle 180) (end_angle 270) (stroke (width 0) (type solid)) (fill (type none)) (uuid "t"))
      (symbol (lib_id "L:E") (at 50.8 50.8 0) (unit 1) (uuid "u") (property "Reference" "U1" (at 0 0 0)) (property "Value" "E" (at 0 0 0)))))";
    std::ofstream(folder / "e.kicad_pro") << "{}";
    const Board board = io::importKicadProject((folder / "e.kicad_pro").string());
    fs::remove_all(folder);
    const auto edge = ellipseOf(board.outline);
    REQUIRE(edge);
    CHECK(edge->along == Catch::Approx(30e6).margin(10));
    CHECK(edge->across == Catch::Approx(20e6).margin(10));
    REQUIRE(board.drawings.size() > 3);
    // The Y of the file points down: turned by 30 degrees there is turned by -30, so by 150, here.
    const auto drawn = ellipseOf(board.drawings[0].points);
    REQUIRE(drawn);
    CHECK(drawn->angle == Catch::Approx(150).margin(0.01));
    CHECK(board.drawings[0].filled);
    CHECK(board.drawings[0].width == 200'000);
    CHECK(drawn->centre == Point{edge->centre.x - 10'000'000, edge->centre.y + 5'000'000});
    // From the right end down to the bottom end of the ellipse, as on the sheet.
    const FootprintGraphic &first = board.drawings[1], &last = board.drawings.back();
    CHECK(first.kind == FootprintGraphic::Kind::Arc);
    CHECK(first.a == Point{edge->centre.x + 15'000'000, edge->centre.y - 10'000'000});
    CHECK(last.b == Point{edge->centre.x + 10'000'000, edge->centre.y - 12'000'000});
    REQUIRE(board.footprints.size() == 1);
    const auto inPart = std::find_if(board.footprints[0].graphics.begin(), board.footprints[0].graphics.end(), [](const FootprintGraphic& g) { return g.kind == FootprintGraphic::Kind::Polygon; });
    REQUIRE(inPart != board.footprints[0].graphics.end());
    const auto silk = ellipseOf(inPart->points);
    REQUIRE(silk);
    CHECK(silk->centre == Point{1'000'000, -2'000'000});
    CHECK(silk->angle == Catch::Approx(150).margin(0.01));
    // The sheet and the symbol, whose own Y points up while its angle is that of the sheet.
    const Schematic& sheet = board.schematic;
    REQUIRE(sheet.drawings.size() > 1);
    const auto onSheet = ellipseOf(sheet.drawings[0].points);
    REQUIRE(onSheet);
    CHECK(onSheet->centre == Point{100'000'000, -50'000'000});
    CHECK(sheet.drawings[1].kind == SymbolGraphic::Kind::Arc);
    CHECK(sheet.drawings[1].a == Point{90'000'000, -80'000'000});
    CHECK(sheet.drawings.back().b == Point{100'000'000, -75'000'000});
    REQUIRE(sheet.symbols.size() == 1);
    REQUIRE(sheet.symbols[0].symbol.graphics.size() == 1);
    const auto inSymbol = ellipseOf(sheet.symbols[0].symbol.graphics[0].points);
    REQUIRE(inSymbol);
    CHECK(inSymbol->centre == Point{1'000'000, 2'000'000});
    CHECK(inSymbol->angle == Catch::Approx(150).margin(0.01));
}
