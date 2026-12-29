#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Calc.h"
#include "ctrleda/core/Length.h"
#include "ctrleda/core/Smith.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/Fabrication.h"
#include "ctrleda/io/KicadExport.h"
#include "ctrleda/io/KicadImport.h"
#include "ctrleda/io/SmithChart.h"

using namespace ctrleda::core;
namespace sm = ctrleda::core::smith;
namespace io = ctrleda::io;
using Catch::Approx;
using sm::Complex;
using Kind = sm::Part::Kind;

TEST_CASE("A dielectric changes with the frequency as Djordjevic and Sarkar say", "[smith]") {
    // Worked out apart from the program by the formula KiCad 11 uses too (1 kHz to 1 THz), FR4 with 4.5 and 0.02 at 1 GHz.
    struct Row { double hertz, epsilon, loss; };
    for (const Row& row : {Row{1e6, 4.896037543471261, 0.01838221198283348}, Row{1e8, 4.632012505218844, 0.019441027625035828}, Row{1e9, 4.5, 0.02}, Row{1e10, 4.367990304205145, 0.020486327492413213}, Row{1e11, 4.2362601418824015, 0.019909814709465783}}) {
        const Complex there = calc::permittivityAt(4.5, 0.02, 1e9, row.hertz);
        CHECK(there.real() == Approx(row.epsilon).epsilon(1e-6));
        CHECK(-there.imag() / there.real() == Approx(row.loss).epsilon(1e-6));
    }
    // Without a loss, a frequency of the datasheet or a frequency asked for nothing changes.
    CHECK(calc::permittivityAt(4.5, 0, 1e9, 1e10) == Complex{4.5, 0});
    CHECK(calc::permittivityAt(4.5, 0.02, 0, 1e10).real() == 4.5);
    CHECK(calc::permittivityAt(4.5, 0.02, 1e9, 0).real() == 4.5);
}

TEST_CASE("What a track loses is near what Hammerstad and Jensen say", "[smith]") {
    // Worked out apart from the program: width, height, copper, permittivity, loss tangent, hertz; dB/m in copper and dielectric.
    struct Row { double w, h, t, er, tan, hertz, copper, dielectric; };
    for (const Row& row : {Row{0.36, 0.2, 0.035, 4.5, 0.02, 1e9, 2.634, 2.923}, Row{0.36, 0.2, 0.035, 4.5, 0.02, 1e10, 8.329, 29.234}, Row{1.1, 0.508, 0.017, 3.66, 0.0037, 1e10, 2.725, 5.043}}) {
        const calc::Losses losses = calc::microstripLosses(row.w, row.h, row.t, row.er, row.tan, row.hertz);
        CHECK(losses.copper == Approx(row.copper).epsilon(0.06));
        CHECK(losses.dielectric == Approx(row.dielectric).epsilon(0.06));
    }
    // A stripline loses in its dielectric whatever its width: pi f sqrt(er) tan / c.
    CHECK(calc::striplineLosses(0.2, 0.5, 0.035, 4, 0.02, 1e9).dielectric == Approx(8.685889638 * 3.14159265 * 1e9 / 299792458.0 * 2 * 0.02));
    CHECK(calc::skinDepth(1e9) == Approx(0.00209).epsilon(0.01));
    // The higher the frequency, the more of the field lies in the board; never more than all of it.
    CHECK(calc::microstripPermittivity(0.36, 0.2, 4.5, 1e9) > calc::microstripPermittivity(0.36, 0.2, 4.5));
    CHECK(calc::microstripPermittivity(0.36, 0.2, 4.5, 1e11) < 4.5);
}

TEST_CASE("Impedance and delay follow the frequency of the signals", "[smith]") {
    Board board;
    board.copperLayers = 4;
    std::vector<Board::StackLayer> stack = defaultStackup(4, fromMm(1.6));
    for (Board::StackLayer& layer : stack) if (!layer.copper) layer.loss = 0.02, layer.measuredAt = 1e9;
    setStackup(board, stack);
    const double ohms = trackImpedance(board, 0, fromMm(0.3)), delay = delayPerMm(board, 1, fromMm(0.3)), epsilon = trackSurround(board, 1).epsilon;
    CHECK(epsilon == Approx(4.5));
    board.signalFrequency = 1e10;
    CHECK(trackSurround(board, 1).epsilon == Approx(calc::permittivityAt(4.5, 0.02, 1e9, 1e10).real()));
    CHECK(trackImpedance(board, 0, fromMm(0.3)) > ohms);
    CHECK(delayPerMm(board, 1, fromMm(0.3)) < delay);
    const TrackLine line = trackLine(board, 0, fromMm(0.3));
    CHECK(line.ohms == Approx(trackImpedance(board, 0, fromMm(0.3))));
    CHECK(line.copperLoss > 0);
    CHECK(line.dielectricLoss > 0);
    CHECK(trackLine(board, 0, fromMm(0.3), 1e9).dielectricLoss < line.dielectricLoss);
    CHECK(trackLine(board, 1, fromMm(0.3), 1e9).epsilon == Approx(4.5));

    // Kept in the file of the board, said in the text of the build.
    const Board again = io::readBoard(io::writeBoard(board));
    CHECK(again.stackup == board.stackup);
    CHECK(again.signalFrequency == 1e10);
    CHECK(io::stackupText(board, "x").find("loss 0.02  at 1 GHz") != std::string::npos);
    Board plain;
    CHECK(io::writeBoard(plain).find("signal_frequency") == std::string::npos);
}

TEST_CASE("The build of a KiCad board comes over, with dielectrics that change with the frequency", "[smith]") {
    const auto read = [](const std::string& stackup) {
        Board board;
        io::importKicadBoard("(kicad_pcb (version 20260511) (general (thickness 1.6)) (layers (0 \"F.Cu\" signal) (4 \"In1.Cu\" signal) (6 \"In2.Cu\" signal) (2 \"B.Cu\" signal) (25 \"Edge.Cuts\" user))\n"
                             "(setup " + stackup + ")\n(gr_rect (start 0 0) (end 20 10) (stroke (width 0.1) (type solid)) (layer \"Edge.Cuts\")))", board);
        return board;
    };
    const Board board = read(R"((stackup (layer "F.SilkS" (type "Top Silk Screen")) (layer "F.Mask" (type "Top Solder Mask") (thickness 0.01))
        (layer "F.Cu" (type "copper") (thickness 0.035))
        (layer "dielectric 1" (type "prepreg") (thickness 0.1 locked) (material "Megtron6") (epsilon_r 3.4) (loss_tangent 0.004) (spec_frequency 1e10) (dielectric_model djordjevic_sarkar))
        (layer "In1.Cu" (type "copper") (thickness 0.0175))
        (layer "dielectric 2" (type "core") (color "FR4 natural") (thickness 0.4) (material "FR4") (epsilon_r 4) (loss_tangent 0.02) addsublayer (thickness 0.8) (material "FR4") (epsilon_r 4.6) (loss_tangent 0.017))
        (layer "In2.Cu" (type "copper") (thickness 0.0175))
        (layer "dielectric 3" (type "prepreg") (thickness 0.1) (dielectric_model djordjevic_sarkar))
        (layer "B.Cu" (type "copper") (thickness 0.035)) (layer "B.Mask" (type "Bottom Solder Mask") (thickness 0.01)) (copper_finish "None") (dielectric_constraints no)))");
    REQUIRE(board.stackup.size() == 7);
    CHECK(board.stackup[1] == Board::StackLayer{false, "Megtron6", fromMm(0.1), 3.4, 0.004, 1e10});
    CHECK(board.stackup[3].thickness == fromMm(1.2));
    CHECK(board.stackup[3].epsilon == Approx(4.4));
    CHECK(board.stackup[3].loss == Approx(0.018));
    CHECK(board.stackup[3].measuredAt == 0);
    CHECK(board.stackup[5].epsilon == 4.5);           // KiCad's own values are not written
    CHECK(board.stackup[5].measuredAt == 1e9);
    CHECK(board.thickness == fromMm(1.505));          // from copper to copper, without the masks
    CHECK(board.stackup[4].name == "In2.Cu");
    // One with too few layers is left out, and said so.
    CHECK(read(R"((stackup (layer "F.Cu" (type "copper") (thickness 0.035)) (layer "dielectric 1" (type "core") (thickness 1.5)) (layer "B.Cu" (type "copper") (thickness 0.035))))").stackup.empty());

    // Written for KiCad and read again: the same build, without the frequency, which KiCad knows from version 11 on.
    Board back;
    for (const auto& [name, text] : io::kicadProjectFiles(board, "x")) if (name == "x.kicad_pcb") io::importKicadBoard(text, back);
    REQUIRE(back.stackup.size() == 7);
    for (std::size_t i = 0; i < 7; ++i) {
        CHECK(back.stackup[i].name == board.stackup[i].name);
        CHECK(back.stackup[i].thickness == board.stackup[i].thickness);
        CHECK(back.stackup[i].epsilon == Approx(board.stackup[i].epsilon));
        CHECK(back.stackup[i].loss == Approx(board.stackup[i].loss));
    }
}

TEST_CASE("Reflections and impedances on a Smith chart", "[smith]") {
    CHECK(std::abs(sm::gammaOf(50, 50)) == Approx(0).margin(1e-12));
    CHECK(sm::gammaOf(0, 50).real() == Approx(-1));
    const Complex load{25, -30};
    const Complex gamma = sm::gammaOf(load, 50);
    CHECK(std::abs(sm::impedanceOf(gamma, 50) - load) < 1e-9);
    CHECK(sm::vswr(sm::gammaOf(100, 50)) == Approx(2));
    CHECK(sm::returnLoss(sm::gammaOf(100, 50)) == Approx(9.542).epsilon(1e-3));
    CHECK(std::isinf(sm::vswr({1, 0})));

    // A quarter of a wave of 70.7 ohm turns 100 ohm into 50: 6 ps/mm at 1 GHz is a wave of 166.67 mm.
    const sm::Part quarter{Kind::Line, 1000.0 / 6 / 4, std::sqrt(5000.0), 6, 0};
    CHECK(std::abs(sm::through(quarter, 100, 1e9) - Complex{50, 0}) < 1e-6);
    // Whatever the length and the load, there is a number: quarters of a wave, open and shorted ends among them.
    for (int eighths = 0; eighths <= 16; ++eighths) {
        for (const Complex end : {Complex{0, 0}, Complex{50, 0}, Complex{100, -20}, Complex{0, 50}, Complex{1e13, 0}}) {
            for (const Kind kind : {Kind::Line, Kind::OpenStub, Kind::ShortStub}) {
                const Complex seen = sm::gammaOf(sm::through({kind, 1000.0 / 6 / 8 * eighths, 50, 6, 0}, end, 1e9), 50);
                CHECK(std::isfinite(std::abs(seen)));
                CHECK(std::abs(seen) <= 1 + 1e-6);
            }
        }
    }
    // An eighth of a wave: an open stub is a capacitor of its impedance, a shorted one a coil.
    const sm::Part open{Kind::OpenStub, 1000.0 / 6 / 8, 50, 6, 0}, shorted{Kind::ShortStub, 1000.0 / 6 / 8, 50, 6, 0};
    CHECK(std::abs(sm::through(open, {1e13, 0}, 1e9) - Complex{0, -50}) < 1e-6);
    CHECK(std::abs(sm::through(shorted, {1e13, 0}, 1e9) - Complex{0, 50}) < 1e-6);
    // A lossy line of 10 dB leaves 20 dB less of a reflection.
    CHECK(sm::returnLoss(sm::gammaOf(sm::through({Kind::Line, 1000, 50, 6, 10}, 0, 1e9), 50)) == Approx(20).epsilon(1e-6));
    CHECK(sm::through({Kind::ShuntR, 100}, 100, 1e9).real() == Approx(50));
    // The way through a part begins at its load and ends where the part does.
    const sm::Part coil{Kind::SeriesL, 10e-9};
    const std::vector<Complex> way = sm::way(coil, load, 1e9, 50);
    CHECK(std::abs(way.front() - gamma) < 1e-12);
    CHECK(std::abs(way.back() - sm::gammaOf(sm::through(coil, load, 1e9), 50)) < 1e-12);

    // Every way to match really does.
    for (const Complex z : {Complex{25, -30}, Complex{200, 0}, Complex{10, 80}, Complex{60, 300}, Complex{45, 5}, Complex{5, 0}, Complex{50, 40}}) {
        const auto ways = sm::matches(z, 50, 868e6);
        INFO(z.real() << " " << z.imag());
        CHECK(ways.size() >= 2);
        for (const auto& parts : ways) {
            CHECK(parts.size() <= 2);
            for (const sm::Part& part : parts) CHECK(part.value > 0);
            CHECK(std::abs(sm::through(parts, z, 868e6) - Complex{50, 0}) < 1e-6);
        }
    }
    CHECK(sm::matches({0, 50}, 50, 1e9).empty());
    const auto matched = sm::matches(50, 50, 1e9);
    REQUIRE(matched.size() == 1);
    CHECK(matched[0].empty());
}

TEST_CASE("Touchstone files are read in every form", "[smith]") {
    const auto one = sm::readTouchstone("! an antenna\n# MHz S MA R 50\n800 0.5 90 ! here\n900 0.1 -45\n", 1);
    REQUIRE(one.frequencies == std::vector<double>{800e6, 900e6});
    CHECK(std::abs(one.at(0, 1, 1) - Complex{0, 0.5}) < 1e-12);
    CHECK(std::abs(one.between(850e6, 1, 1) - (one.at(0, 1, 1) + one.at(1, 1, 1)) / 2.0) < 1e-9);
    CHECK(std::abs(one.between(1, 1, 1) - one.at(0, 1, 1)) < 1e-12);
    // Two ports by columns, with noise after them; the ports told by the numbers.
    const auto two = sm::readTouchstone("# GHz S RI R 75\n1 .1 0 .2 0 .3 0 .4 0\n2 .1 0 .2 0 .3 0 .4 0\n1 2 0.5 90 0.2\n");
    CHECK(two.ports == 2);
    CHECK(two.reference == 75);
    CHECK(two.frequencies.size() == 2);
    CHECK(two.at(0, 2, 1).real() == Approx(0.2));
    CHECK(two.at(0, 1, 2).real() == Approx(0.3));
    // Three ports by rows over several lines; decibels; no options at all means GHz S MA R 50.
    const auto three = sm::readTouchstone("# HZ S DB\n5 -20 0 0 0 0 0\n 0 0 -40 180 0 0\n 0 0 0 0 0 0\n", 3);
    CHECK(three.at(0, 1, 1).real() == Approx(0.1));
    CHECK(three.at(0, 2, 2).real() == Approx(-0.01));
    CHECK(sm::readTouchstone("1 0.5 0\n").frequencies[0] == 1e9);
    // Impedances, divided by the reference as version 1 does.
    CHECK(std::abs(sm::readTouchstone("# GHz Z RI R 50\n1 2 0\n").at(0, 1, 1) - sm::gammaOf(100, 50)) < 1e-12);
    const auto second = sm::readTouchstone("[Version] 2.0\n# GHz S RI R 50\n[Number of Ports] 2\n[Two-Port Data Order] 12_21\n[Network Data]\n1 .1 0 .2 0 .3 0 .4 0\n[End]\n");
    CHECK(second.at(0, 1, 2).real() == Approx(0.2));
    CHECK(sm::portsOfName("a.b/x.S2P") == 2);
    CHECK(sm::portsOfName("x.s12p") == 12);
    CHECK(sm::portsOfName("x.sp") == 0);
    for (const char* wrong : {"", "! only a remark\n", "hello\n", "# GHz H RI R 50\n1 2 3 4 5 6 7 8 9\n", "1 2 3 4\n", "# GHz S RI R -5\n1 0 0\n", "1 nan 0\n"}) CHECK_THROWS_AS(sm::readTouchstone(wrong), std::runtime_error);
}

TEST_CASE("A Smith chart is drawn, and an AC simulation gives its impedances", "[smith]") {
    const std::string svg = io::smithSvg({{"load <1>", {sm::gammaOf({25, -30}, 50)}}, {"S11", {{0, 0}, {0.5, 0.5}}, {1e6, 2e9}}}, 50, true);
    CHECK(svg.rfind("<svg", 0) == 0);
    CHECK(svg.find("load &lt;1&gt;") != std::string::npos);
    CHECK(svg.find("S11, 1 MHz - 2 GHz") != std::string::npos);
    CHECK(svg.find("nan") == std::string::npos);
    // Each circle holds the impedances it stands for.
    for (const io::SmithCircle& circle : io::smithGrid()) {
        for (const double other : {0.1, 1.0, 7.0}) {
            const Complex z = circle.reactance ? Complex{other, circle.value} : Complex{circle.value, other};
            CHECK(std::abs(sm::gammaOf(z, 1) - Complex{circle.x, circle.y}) == Approx(circle.radius));
        }
    }

    Schematic schematic;
    const auto place = [&](const std::string& reference, const std::string& value, const std::string& a, const std::string& b) {
        SchSymbol symbol;
        symbol.reference = reference, symbol.value = value;
        symbol.symbol.pins = {{}, {}};
        symbol.symbol.pins[0].number = "1", symbol.symbol.pins[1].number = "2";
        symbol.symbol.pins[1].at = {fromMm(10), 0};
        symbol.position = {0, fromMm(20.0 * static_cast<double>(schematic.symbols.size()))};
        schematic.symbols.push_back(symbol);
        for (const auto& [net, pin] : {std::pair{a, 0}, std::pair{b, 1}}) {
            schematic.labels.push_back({net, pinPosition(symbol, symbol.symbol.pins[static_cast<std::size_t>(pin)])});
        }
    };
    place("V1", "AC 1", "IN", "GND");
    place("R1", "100", "IN", "GND");
    io::SimResult result;
    result.complex = true;
    result.names = {"frequency", "v(in)", "i(v1)"};
    result.real = {{1e6, 2e6}, {1, 1}, {-0.01, 0}};
    result.imag = {{0, 0}, {0, 0}, {0, 0}};
    const auto seen = io::sourceImpedances(schematic, result);
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].first == "V1");
    CHECK(seen[0].second.at(0, 1, 1).real() == Approx(1.0 / 3));   // 100 ohm
    CHECK(seen[0].second.at(1, 1, 1).real() == Approx(1));         // open
    result.names[2] = "i(v2)";
    CHECK(io::sourceImpedances(schematic, result).empty());
    // With ngspice itself: 100 ohm beside 10 pF.
    if (!io::findNgspice().empty()) {
        place("C1", "10p", "IN", "GND");
        io::SimAnalysis analysis;
        analysis.kind = io::SimAnalysis::Kind::Ac;
        analysis.start = 1e6, analysis.stop = 1e9, analysis.points = 10;
        const io::SimResult run = io::runSimulation(schematic, analysis, {"IN", "i(V1)"});
        INFO(run.error << run.log);
        const auto real = io::sourceImpedances(schematic, run);
        REQUIRE(real.size() == 1);
        for (std::size_t i = 0; i < real[0].second.frequencies.size(); ++i) {
            const Complex expected = 1.0 / Complex{0.01, 2 * 3.14159265358979 * real[0].second.frequencies[i] * 10e-12};
            CHECK(std::abs(real[0].second.at(i, 1, 1) - sm::gammaOf(expected, 50)) < 1e-4);
        }
    }
    double hertz = 0;
    for (const char* text : {"100M", "100 MHz", "100meg", "1e8", "0.1G"}) {
        CHECK(io::spiceFrequency(text, hertz));
        CHECK(hertz == Approx(1e8));
    }
}
