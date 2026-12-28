#include <catch2/catch_test_macros.hpp>

#include "ctrleda/core/Barcode.h"
#include "ctrleda/io/BoardFile.h"
#include "helpers.h"

#include <cmath>
#include <cstdlib>
#include <fstream>

using namespace ctrleda;
using namespace ctrleda::core;

namespace {
std::string row(const std::vector<bool>& cells) {
    std::string text;
    for (bool cell : cells) text += cell ? '#' : '.';
    return text;
}
}  // namespace

TEST_CASE("A Data Matrix is the one of the standard's example", "[barcode]") {
    // ISO 16022, annex: "123456" as 10 x 10 cells, codewords 142 164 186 114 25 5 88 102.
    const char* const wanted[10] = {"#.#.#.#.#.", "##..#.##.#", "##.....#..", "##...###.#", "##....#...", "#.....####", "###.##...." , "####.##..#", "#..###.#..", "##########"};
    const std::vector<std::vector<bool>> cells = barcodeCells(Barcode::Kind::DataMatrix, "123456");
    REQUIRE(cells.size() == 10);
    for (std::size_t i = 0; i < 10; ++i) CHECK(row(cells[i]) == wanted[i]);
    CHECK(barcodeCells(Barcode::Kind::DataMatrix, std::string(60, 'x')).size() == 32);
    CHECK_THROWS(barcodeCells(Barcode::Kind::DataMatrix, std::string(200, 'x')));
}

TEST_CASE("Codes have the size and the marks their standards give them", "[barcode]") {
    const auto qr = barcodeCells(Barcode::Kind::Qr, "HELLO WORLD", 2);
    REQUIRE(qr.size() == 21);
    CHECK(row(qr[0]).substr(0, 8) == "#######.");
    CHECK(barcodeCells(Barcode::Kind::Qr, std::string(500, 'a'), 0).size() > 60);
    CHECK_THROWS(barcodeCells(Barcode::Kind::Qr, std::string(4000, 'a'), 3));
    // Code 128: start, a sign for each letter or pair of digits, the check and the stop: 11 cells each and 13.
    CHECK(barcodeCells(Barcode::Kind::Code128, "ABC")[0].size() == 11 * 5 + 13);
    CHECK(barcodeCells(Barcode::Kind::Code128, "123456")[0].size() == 11 * 5 + 13);
    CHECK(row(barcodeCells(Barcode::Kind::Code128, "A")[0]).substr(0, 11) == "##.#..#....");
    CHECK(barcodeCells(Barcode::Kind::Code39, "A1")[0].size() == 4 * 15 + 3);
    CHECK_THROWS(barcodeCells(Barcode::Kind::Code39, "\xC3\xA1"));
    CHECK_THROWS(barcodeCells(Barcode::Kind::Code128, "\xC3\xA1"));
    CHECK_THROWS(barcodeCells(Barcode::Kind::Qr, ""));
    // For a look with a reader from outside: the cells as a picture.
    if (const char* folder = std::getenv("CTRLEDA_BARCODES")) {
        int n = 0;
        for (const auto& [kind, text, level] : {std::tuple{Barcode::Kind::Qr, std::string("HELLO WORLD"), 2}, std::tuple{Barcode::Kind::Qr, std::string("https://example.com/b?sn=000123&r=A"), 1},
                                                std::tuple{Barcode::Kind::Qr, std::string("0123456789012345"), 3}, std::tuple{Barcode::Kind::Qr, std::string(400, 'k') + "end", 0},
                                                std::tuple{Barcode::Kind::Qr, std::string("ctrlEDA \xC5\xBElt\xC3\xBD"), 1}, std::tuple{Barcode::Kind::DataMatrix, std::string("CTRL-0042 rev B"), 1}}) {
            std::ofstream file(std::string(folder) + "/" + std::to_string(n++) + ".txt");
            file << text << '\n';
            for (const auto& cells : barcodeCells(kind, text, level)) file << row(cells) << '\n';
        }
    }
}

TEST_CASE("A code on the board is one group, follows its variables and can be changed", "[barcode]") {
    Board board;
    board.name = "demo";
    board.setRectangularOutline(fromMm(50), fromMm(50));
    board.schematic.sheet.revision = "A";
    Barcode code;
    code.text = "${NAME}-${REVISION}";
    code.width = fromMm(12);
    code.showText = true;
    const Point centre{fromMm(20), fromMm(30)};
    REQUIRE(addBarcode(board, code, centre, 30) == 0);
    CHECK(board.barcodes[0].drawn == "demo-A");
    CHECK(std::abs(barcodeAngle(board, 0) - 30) < 0.05);
    CHECK(std::abs(toMm(barcodeCentre(board, 0).x) - 20) < 0.001);
    CHECK(std::abs(toMm(barcodeCentre(board, 0).y) - 30) < 0.001);
    CHECK(board.drawings.back().text == "demo-A");
    // Moved with its group, then the revision changes: drawn anew where it is.
    for (FootprintGraphic& drawing : board.drawings) {
        drawing.a.x += fromMm(5);
        for (Point& p : drawing.points) p.x += fromMm(5);
    }
    board.schematic.sheet.revision = "B";
    refreshBarcodes(board);
    CHECK(board.barcodes[0].drawn == "demo-B");
    CHECK(std::abs(toMm(barcodeCentre(board, 0).x) - 25) < 0.001);
    const Board again = io::readBoard(io::writeBoard(board));
    CHECK(again.barcodes == board.barcodes);
    // On the back it is mirrored, and its turn is still read right.
    code.back = true, code.kind = Barcode::Kind::Code128, code.showText = false;
    addBarcode(board, code, {fromMm(10), fromMm(10)}, 90);
    CHECK(std::abs(barcodeAngle(board, 1) - 90) < 0.05);
    CHECK(std::abs(toMm(barcodeCentre(board, 1).x) - 10) < 0.001);
    // Its drawings deleted, it is forgotten.
    const int group = board.barcodes[0].group;
    std::erase_if(board.drawings, [&](const FootprintGraphic& drawing) { return drawing.group == group; });
    refreshBarcodes(board);
    CHECK(board.barcodes.size() == 1);
}
