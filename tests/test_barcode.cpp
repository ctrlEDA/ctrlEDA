#include <catch2/catch_test_macros.hpp>

#include "ctrleda/core/Barcode.h"
#include "ctrleda/io/BoardFile.h"
#include "helpers.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <set>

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

// A reader of its own for the codes, after the tables and the placement of ISO/IEC 15417, 16388 and 16022.
namespace {

using Cells = std::vector<std::vector<bool>>;

std::string runsOf(const std::vector<bool>& bars, std::size_t from, std::size_t count) {
    std::string widths;
    std::size_t i = from;
    while (i < bars.size() && widths.size() < count) {
        std::size_t n = i;
        while (n < bars.size() && bars[n] == bars[i]) ++n;
        widths += static_cast<char>('0' + (n - i)), i = n;
    }
    return widths;
}

std::uint8_t times(std::uint8_t a, std::uint8_t b) {   // in the field of Data Matrix, x^8 + x^5 + x^3 + x^2 + 1
    unsigned r = 0;
    for (int i = 7; i >= 0; --i) {
        r <<= 1;
        if (r & 0x100) r ^= 0x12D;
        if (b >> i & 1) r ^= a;
    }
    return static_cast<std::uint8_t>(r);
}

std::string readDataMatrix(const Cells& cells, int dataWords, int checkWords) {
    // Without the borders of its regions.
    const int size = static_cast<int>(cells.size()), regions = size > 26 ? 2 : 1, side = size / regions, n = size - 2 * regions;
    std::vector<int> grid(static_cast<std::size_t>(n * n), 0);
    const auto dark = [&](int y, int x) { return cells[static_cast<std::size_t>(y + 1 + y / (side - 2) * 2)][static_cast<std::size_t>(x + 1 + x / (side - 2) * 2)]; };
    std::vector<std::uint8_t> words;
    const auto bit = [&](int r, int c, std::uint8_t& word) {
        if (r < 0) r += n, c += 4 - (n + 4) % 8;
        if (c < 0) c += n, r += 4 - (n + 4) % 8;
        REQUIRE(grid[static_cast<std::size_t>(r * n + c)] == 0);
        grid[static_cast<std::size_t>(r * n + c)] = 1;
        word = static_cast<std::uint8_t>(word << 1 | (dark(r, c) ? 1 : 0));
    };
    const auto take = [&](std::initializer_list<std::pair<int, int>> places) {
        std::uint8_t word = 0;
        for (const auto& [r, c] : places) bit(r, c, word);
        words.push_back(word);
    };
    const auto shape = [&](int r, int c) { take({{r - 2, c - 2}, {r - 2, c - 1}, {r - 1, c - 2}, {r - 1, c - 1}, {r - 1, c}, {r, c - 2}, {r, c - 1}, {r, c}}); };
    const auto free = [&](int r, int c) { return r >= 0 && r < n && c >= 0 && c < n && grid[static_cast<std::size_t>(r * n + c)] == 0; };
    for (int r = 4, c = 0; r < n || c < n;) {
        if (r == n && c == 0) take({{n - 1, 0}, {n - 1, 1}, {n - 1, 2}, {0, n - 2}, {0, n - 1}, {1, n - 1}, {2, n - 1}, {3, n - 1}});
        if (r == n - 2 && c == 0 && n % 4) take({{n - 3, 0}, {n - 2, 0}, {n - 1, 0}, {0, n - 4}, {0, n - 3}, {0, n - 2}, {0, n - 1}, {1, n - 1}});
        if (r == n - 2 && c == 0 && n % 8 == 4) take({{n - 3, 0}, {n - 2, 0}, {n - 1, 0}, {0, n - 2}, {0, n - 1}, {1, n - 1}, {2, n - 1}, {3, n - 1}});
        if (r == n + 4 && c == 2 && n % 8 == 0) take({{n - 1, 0}, {n - 1, n - 1}, {0, n - 3}, {0, n - 2}, {0, n - 1}, {1, n - 3}, {1, n - 2}, {1, n - 1}});
        for (; r >= 0 && c < n; r -= 2, c += 2) if (free(r, c)) shape(r, c);
        ++r, c += 3;
        for (; r < n && c >= 0; r += 2, c -= 2) if (free(r, c)) shape(r, c);
        r += 3, ++c;
    }
    REQUIRE(words.size() == static_cast<std::size_t>(dataWords + checkWords));
    // The word as a polynomial is zero at each root of the code: nothing in it is damaged.
    std::uint8_t root = 1;
    for (int k = 1; k <= checkWords; ++k) {
        root = times(root, 2);
        std::uint8_t sum = 0;
        for (std::uint8_t word : words) sum = static_cast<std::uint8_t>(times(sum, root) ^ word);
        REQUIRE(sum == 0);
    }
    std::string text;
    bool high = false;
    for (int i = 0; i < dataWords; ++i) {
        const int word = words[static_cast<std::size_t>(i)];
        if (word == 129) break;
        if (word == 235) { high = true; continue; }
        if (word >= 130 && word <= 229) text += static_cast<char>('0' + (word - 130) / 10), text += static_cast<char>('0' + (word - 130) % 10);
        else text += static_cast<char>(word - 1 + (high ? 128 : 0)), high = false;
    }
    return text;
}

// The 107 signs of Code 128 as widths of bar and gap.
const char* const kSigns =
    "212222222122222221121223121322131222122213122312132212221213221312231212112232122132122231113222123122123221223211221132221231213212223112312131311222321122321221312212322112322211"
    "212123212321232121111323131123131321112313132113132311211313231113231311112133112331132131113123113321133121313121211331231131213113213311213131311123311321331121312113312311332111"
    "314111221411431111111224111422121124121421141122141221112214112412122114122411142112142211241211221114413111241112134111111242121142121241114212124112124211411212421112421211212141"
    "214121412121111143111341131141114113114311411113411311113141114131311141411131211412211214211232";

std::string readCode128(const std::vector<bool>& bars) {
    std::vector<int> words;
    for (std::size_t at = 0; at + 13 < bars.size() + 2 && bars.size() - at > 13; at += 11) {
        const std::string widths = runsOf(bars, at, 6);
        for (int i = 0; i < 106; ++i) if (widths == std::string(kSigns + 6 * i, 6)) words.push_back(i);
    }
    REQUIRE(runsOf(bars, bars.size() - 13, 7) == "2331112");
    REQUIRE(words.size() == (bars.size() - 13) / 11);
    long sum = words[0];
    for (std::size_t i = 1; i + 1 < words.size(); ++i) sum += static_cast<long>(i) * words[i];
    REQUIRE(sum % 103 == words.back());
    std::string text;
    int set = words[0];   // 104: letters, 105: pairs of digits
    for (std::size_t i = 1; i + 1 < words.size(); ++i) {
        if (set == 105 && words[i] < 100) text += static_cast<char>('0' + words[i] / 10), text += static_cast<char>('0' + words[i] % 10);
        else if (words[i] == 100) set = 104;
        else if (words[i] == 99) set = 105;
        else text += static_cast<char>(words[i] + 32);
    }
    return text;
}

std::string readCode39(const std::vector<bool>& bars) {
    // Which two bars and which gap of a sign are wide (ISO/IEC 16388): the digits by the bars, the gap says which tens.
    static const std::string signs = "1234567890ABCDEFGHIJKLMNOPQRSTUVWXYZ-. *";
    static const char* const wideBars[10] = {"10001", "01001", "11000", "00101", "10100", "01100", "00011", "10010", "01010", "00110"};
    std::string text;
    std::size_t at = 0;
    while (at < bars.size()) {
        std::string widths = runsOf(bars, at, 9);
        REQUIRE(widths.size() == 9);
        const char narrow = *std::min_element(widths.begin(), widths.end());
        std::string thick, gaps;
        for (std::size_t i = 0; i < 9; ++i) (i % 2 ? gaps : thick) += widths[i] > narrow ? '1' : '0', at += static_cast<std::size_t>(widths[i] - '0');
        while (at < bars.size() && !bars[at]) ++at;
        if (thick == "00000") {   // the four signs with three wide gaps
            text += gaps == "1110" ? '$' : gaps == "1101" ? '/' : gaps == "1011" ? '+' : '%';
            continue;
        }
        const auto digit = std::find(std::begin(wideBars), std::end(wideBars), thick) - std::begin(wideBars);
        const std::size_t tens = gaps == "0100" ? 0 : gaps == "0010" ? 1 : gaps == "0001" ? 2 : 3;
        REQUIRE(digit < 10);
        text += signs[tens * 10 + static_cast<std::size_t>(digit)];
    }
    return text;
}

}  // namespace

TEST_CASE("What is printed can be read again: every size of Data Matrix, all signs of the bar codes", "[barcode]") {
    static constexpr int sizes[][3] = {{10, 3, 5}, {12, 5, 7}, {14, 8, 10}, {16, 12, 12}, {18, 18, 14}, {20, 22, 18}, {22, 30, 20}, {24, 36, 24}, {26, 44, 28}, {32, 62, 36}, {36, 86, 42}, {40, 114, 48}, {44, 144, 56}, {48, 174, 68}};
    std::set<int> seen;
    std::string text;
    for (int length = 1; length <= 174; ++length) {
        text += static_cast<char>(length % 7 == 0 ? '0' + length % 10 : 33 + length * 31 % 94);
        Cells cells;
        try {
            cells = barcodeCells(Barcode::Kind::DataMatrix, text);
        } catch (const std::invalid_argument&) {
            break;
        }
        for (const auto& [size, data, check] : sizes) {
            if (static_cast<int>(cells.size()) != size) continue;
            CHECK(readDataMatrix(cells, data, check) == text);
            seen.insert(size);
        }
    }
    CHECK(seen.size() == 14);
    CHECK(readDataMatrix(barcodeCells(Barcode::Kind::DataMatrix, "\xE1" "1234567"), 8, 10) == "\xE1" "1234567");

    std::string all;
    for (int c = 32; c < 127; ++c) all += static_cast<char>(c);
    for (const std::string& one : {all, std::string("12345678"), std::string("ABC123456"), std::string("A1234567B"), std::string("0123"), std::string("7"), std::string("99-1234567890")}) {
        CHECK(readCode128(barcodeCells(Barcode::Kind::Code128, one)[0]) == one);
    }
    CHECK(readCode39(barcodeCells(Barcode::Kind::Code39, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-. $/+%")[0]) == "*0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-. $/+%*");
}
