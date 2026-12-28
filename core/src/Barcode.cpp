#include "ctrleda/core/Barcode.h"

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/Schematic.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace ctrleda::core {

namespace {

using Bytes = std::vector<std::uint8_t>;
using Cells = std::vector<std::vector<bool>>;
constexpr double kPi = 3.14159265358979323846;

// Error correction of Reed and Solomon over GF(256) with the polynomial of the code; the roots begin at alpha^first.
std::uint8_t multiply(std::uint8_t a, std::uint8_t b, int polynomial) {
    int product = 0;
    for (int bit = 7; bit >= 0; --bit) {
        product = (product << 1) ^ ((product >> 7) * polynomial);
        product ^= ((b >> bit) & 1) * a;
    }
    return static_cast<std::uint8_t>(product);
}

Bytes remainder(const Bytes& data, int count, int polynomial, int first) {
    Bytes divisor(static_cast<std::size_t>(count));
    divisor.back() = 1;
    std::uint8_t root = 1;
    for (int i = 0; i < first; ++i) root = multiply(root, 2, polynomial);
    for (int i = 0; i < count; ++i) {
        for (std::size_t j = 0; j < divisor.size(); ++j) {
            divisor[j] = multiply(divisor[j], root, polynomial);
            if (j + 1 < divisor.size()) divisor[j] ^= divisor[j + 1];
        }
        root = multiply(root, 2, polynomial);
    }
    Bytes rest(divisor.size());
    for (std::uint8_t byte : data) {
        const std::uint8_t factor = byte ^ rest.front();
        rest.erase(rest.begin());
        rest.push_back(0);
        for (std::size_t j = 0; j < rest.size(); ++j) rest[j] ^= multiply(divisor[j], factor, polynomial);
    }
    return rest;
}

// ---- QR (ISO 18004), the text as bytes, or as digits when it is only digits, or letters when it is only the 45 of them -------

constexpr int kQrEcc[4][40] = {
    {7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28, 28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28},
    {13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30, 28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28, 30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30}};
constexpr int kQrBlocks[4][40] = {
    {1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8, 8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25},
    {1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49},
    {1, 1, 2, 2, 4, 4, 6, 6, 8, 8, 8, 10, 12, 16, 12, 17, 16, 18, 21, 20, 23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68},
    {1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25, 25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81}};

int qrRawModules(int version) {
    int modules = (16 * version + 128) * version + 64;
    if (version >= 2) {
        const int align = version / 7 + 2;
        modules -= (25 * align - 10) * align - 55;
        if (version >= 7) modules -= 36;
    }
    return modules;
}

std::vector<int> qrAlignment(int version) {
    if (version == 1) return {};
    const int count = version / 7 + 2, size = version * 4 + 17;
    const int step = version == 32 ? 26 : (version * 4 + count * 2 + 1) / (count * 2 - 2) * 2;
    std::vector<int> places(static_cast<std::size_t>(count));
    places[0] = 6;
    for (int i = count - 1, at = size - 7; i >= 1; --i, at -= step) places[static_cast<std::size_t>(i)] = at;
    return places;
}

Cells qrCells(const std::string& text, int level) {
    level = std::clamp(level, 0, 3);
    static const std::string letters = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    const bool digits = !text.empty() && text.find_first_not_of("0123456789") == std::string::npos;
    const bool alpha = !digits && !text.empty() && text.find_first_not_of(letters) == std::string::npos;
    const int count = static_cast<int>(text.size());
    std::vector<bool> bits;
    const auto put = [&](unsigned value, int length) { for (int i = length - 1; i >= 0; --i) bits.push_back((value >> i) & 1); };
    int version = 1, capacity = 0;
    for (;; ++version) {
        if (version > 40) throw std::invalid_argument("the text is too long for a QR code");
        const int row = version - 1;
        capacity = (qrRawModules(version) / 8 - kQrEcc[level][row] * kQrBlocks[level][row]) * 8;
        const int group = version < 10 ? 0 : version < 27 ? 1 : 2;
        const int lengthBits = digits ? 10 + 2 * group : alpha ? 9 + 2 * group : group == 0 ? 8 : 16;
        const int dataBits = digits ? count / 3 * 10 + (count % 3 == 0 ? 0 : count % 3 == 1 ? 4 : 7) : alpha ? count / 2 * 11 + count % 2 * 6 : count * 8;
        if (4 + lengthBits + dataBits > capacity) continue;
        put(digits ? 1 : alpha ? 2 : 4, 4);
        put(static_cast<unsigned>(count), lengthBits);
        break;
    }
    if (digits) {
        for (int i = 0; i < count; i += 3) {
            const std::string part = text.substr(static_cast<std::size_t>(i), 3);
            put(static_cast<unsigned>(std::stoi(part)), static_cast<int>(part.size()) * 3 + 1);
        }
    } else if (alpha) {
        for (int i = 0; i < count; i += 2) {
            const unsigned first = static_cast<unsigned>(letters.find(text[static_cast<std::size_t>(i)]));
            if (i + 1 < count) put(first * 45 + static_cast<unsigned>(letters.find(text[static_cast<std::size_t>(i) + 1])), 11);
            else put(first, 6);
        }
    } else {
        for (char c : text) put(static_cast<std::uint8_t>(c), 8);
    }
    put(0, std::min(4, capacity - static_cast<int>(bits.size())));
    put(0, (8 - static_cast<int>(bits.size() % 8)) % 8);
    for (unsigned pad = 0xEC; static_cast<int>(bits.size()) < capacity; pad ^= 0xEC ^ 0x11) put(pad, 8);
    Bytes data(bits.size() / 8);
    for (std::size_t i = 0; i < bits.size(); ++i) data[i / 8] = static_cast<std::uint8_t>(data[i / 8] | (bits[i] ? 1 : 0) << (7 - i % 8));

    // In blocks, each with its own correction, laid one byte of each after the other.
    const int blocks = kQrBlocks[level][version - 1], correction = kQrEcc[level][version - 1], raw = qrRawModules(version) / 8;
    const int shortBlocks = blocks - raw % blocks, shortLength = raw / blocks;
    std::vector<Bytes> parts;
    std::size_t at = 0;
    for (int i = 0; i < blocks; ++i) {
        const std::size_t length = static_cast<std::size_t>(shortLength - correction + (i < shortBlocks ? 0 : 1));
        Bytes part(data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + length));
        at += length;
        const Bytes check = remainder(part, correction, 0x11D, 0);
        if (i < shortBlocks) part.push_back(0);
        part.insert(part.end(), check.begin(), check.end());
        parts.push_back(part);
    }
    Bytes all;
    for (std::size_t i = 0; i < parts[0].size(); ++i) {
        for (std::size_t j = 0; j < parts.size(); ++j) {
            if (i != static_cast<std::size_t>(shortLength - correction) || static_cast<int>(j) >= shortBlocks) all.push_back(parts[j][i]);
        }
    }

    const int size = version * 4 + 17;
    Cells cells(static_cast<std::size_t>(size), std::vector<bool>(static_cast<std::size_t>(size))), fixed = cells;
    const auto set = [&](int x, int y, bool dark) {
        cells[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = dark;
        fixed[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = true;
    };
    for (int i = 0; i < size; ++i) set(6, i, i % 2 == 0), set(i, 6, i % 2 == 0);
    for (const auto& [cx, cy] : {std::pair{3, 3}, std::pair{size - 4, 3}, std::pair{3, size - 4}}) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int x = cx + dx, y = cy + dy, far = std::max(std::abs(dx), std::abs(dy));
                if (x >= 0 && x < size && y >= 0 && y < size) set(x, y, far != 2 && far != 4);
            }
        }
    }
    const std::vector<int> align = qrAlignment(version);
    for (std::size_t i = 0; i < align.size(); ++i) {
        for (std::size_t j = 0; j < align.size(); ++j) {
            if ((i == 0 && j == 0) || (i == 0 && j + 1 == align.size()) || (i + 1 == align.size() && j == 0)) continue;
            for (int dy = -2; dy <= 2; ++dy) for (int dx = -2; dx <= 2; ++dx) set(align[i] + dx, align[j] + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
        }
    }
    const auto format = [&](int mask) {
        static constexpr int kLevel[4] = {1, 0, 3, 2};
        const int word = kLevel[level] << 3 | mask;
        int rest = word;
        for (int i = 0; i < 10; ++i) rest = (rest << 1) ^ ((rest >> 9) * 0x537);
        const int value = (word << 10 | rest) ^ 0x5412;
        const auto bit = [&](int i) { return ((value >> i) & 1) != 0; };
        for (int i = 0; i <= 5; ++i) set(8, i, bit(i));
        set(8, 7, bit(6)), set(8, 8, bit(7)), set(7, 8, bit(8));
        for (int i = 9; i < 15; ++i) set(14 - i, 8, bit(i));
        for (int i = 0; i < 8; ++i) set(size - 1 - i, 8, bit(i));
        for (int i = 8; i < 15; ++i) set(8, size - 15 + i, bit(i));
        set(8, size - 8, true);
    };
    format(0);
    if (version >= 7) {
        int rest = version;
        for (int i = 0; i < 12; ++i) rest = (rest << 1) ^ ((rest >> 11) * 0x1F25);
        const int value = version << 12 | rest;
        for (int i = 0; i < 18; ++i) {
            const bool dark = (value >> i) & 1;
            set(size - 11 + i % 3, i / 3, dark), set(i / 3, size - 11 + i % 3, dark);
        }
    }
    std::size_t next = 0;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vertical = 0; vertical < size; ++vertical) {
            for (int j = 0; j < 2; ++j) {
                const int x = right - j, y = ((right + 1) & 2) == 0 ? size - 1 - vertical : vertical;
                if (fixed[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] || next >= all.size() * 8) continue;
                cells[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = (all[next / 8] >> (7 - next % 8)) & 1;
                ++next;
            }
        }
    }
    const auto masked = [&](int mask) {
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                if (fixed[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)]) continue;
                bool turn = false;
                switch (mask) {
                    case 0: turn = (x + y) % 2 == 0; break;
                    case 1: turn = y % 2 == 0; break;
                    case 2: turn = x % 3 == 0; break;
                    case 3: turn = (x + y) % 3 == 0; break;
                    case 4: turn = (x / 3 + y / 2) % 2 == 0; break;
                    case 5: turn = x * y % 2 + x * y % 3 == 0; break;
                    case 6: turn = (x * y % 2 + x * y % 3) % 2 == 0; break;
                    default: turn = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
                }
                if (turn) cells[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = !cells[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];
            }
        }
    };
    const auto penalty = [&] {
        long worth = 0;
        int dark = 0;
        for (const bool byRow : {true, false}) {
            const auto cell = [&](int a, int b) { return byRow ? cells[static_cast<std::size_t>(a)][static_cast<std::size_t>(b)] : cells[static_cast<std::size_t>(b)][static_cast<std::size_t>(a)]; };
            for (int a = 0; a < size; ++a) {
                int run = 1;
                for (int b = 1; b <= size; ++b) {
                    if (b < size && cell(a, b) == cell(a, b - 1)) { ++run; continue; }
                    if (run >= 5) worth += run - 2;
                    run = 1;
                }
                for (int b = 0; b + 11 <= size; ++b) {
                    static constexpr bool pattern[2][11] = {{1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0}, {0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1}};
                    for (const auto& one : pattern) {
                        bool like = true;
                        for (int k = 0; k < 11 && like; ++k) like = cell(a, b + k) == one[k];
                        if (like) worth += 40;
                    }
                }
            }
        }
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const auto cell = [&](int cx, int cy) { return cells[static_cast<std::size_t>(cy)][static_cast<std::size_t>(cx)]; };
                dark += cell(x, y);
                if (x + 1 < size && y + 1 < size && cell(x, y) == cell(x + 1, y) && cell(x, y) == cell(x, y + 1) && cell(x, y) == cell(x + 1, y + 1)) worth += 3;
            }
        }
        const int total = size * size;
        return worth + (std::abs(dark * 20 - total * 10) + total - 1) / total * 10L - 10;
    };
    int best = 0;
    long least = 0;
    for (int mask = 0; mask < 8; ++mask) {
        masked(mask), format(mask);
        const long worth = penalty();
        if (mask == 0 || worth < least) best = mask, least = worth;
        masked(mask);
    }
    masked(best), format(best);
    return cells;
}

// ---- Data Matrix, ECC 200 (ISO 16022), square ------------------------------------------------------------------------------

Cells dataMatrixCells(const std::string& text) {
    // Size over all, regions on a side, codewords of data and of correction.
    static constexpr int sizes[][4] = {{10, 1, 3, 5}, {12, 1, 5, 7}, {14, 1, 8, 10}, {16, 1, 12, 12}, {18, 1, 18, 14}, {20, 1, 22, 18}, {22, 1, 30, 20}, {24, 1, 36, 24},
                                       {26, 1, 44, 28}, {32, 2, 62, 36}, {36, 2, 86, 42}, {40, 2, 114, 48}, {44, 2, 144, 56}, {48, 2, 174, 68}};
    Bytes data;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const std::uint8_t c = static_cast<std::uint8_t>(text[i]);
        if (std::isdigit(c) && i + 1 < text.size() && std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
            data.push_back(static_cast<std::uint8_t>(130 + (c - '0') * 10 + (text[i + 1] - '0')));
            ++i;
        } else if (c < 128) {
            data.push_back(static_cast<std::uint8_t>(c + 1));
        } else {
            data.push_back(235);
            data.push_back(static_cast<std::uint8_t>(c - 127));
        }
    }
    const int* chosen = nullptr;
    for (const auto& size : sizes) {
        if (static_cast<int>(data.size()) <= size[2]) { chosen = size; break; }
    }
    if (!chosen) throw std::invalid_argument("the text is too long for a Data Matrix of up to 48 x 48 cells");
    if (static_cast<int>(data.size()) < chosen[2]) data.push_back(129);
    while (static_cast<int>(data.size()) < chosen[2]) {
        const int value = 129 + (149 * (static_cast<int>(data.size()) + 1)) % 253 + 1;
        data.push_back(static_cast<std::uint8_t>(value <= 254 ? value : value - 254));
    }
    const Bytes check = remainder(data, chosen[3], 0x12D, 1);
    data.insert(data.end(), check.begin(), check.end());

    // The codewords in their places on the plain matrix, without the borders of the regions.
    const int regions = chosen[1], region = chosen[0] / regions - 2, rows = region * regions, columns = rows;
    std::vector<int> place(static_cast<std::size_t>(rows * columns), -1);
    const auto module = [&](int row, int column, int word, int bit) {
        if (row < 0) row += rows, column += 4 - (rows + 4) % 8;
        if (column < 0) column += columns, row += 4 - (columns + 4) % 8;
        place[static_cast<std::size_t>(row * columns + column)] = word * 8 + bit;
    };
    const auto utah = [&](int row, int column, int word) {
        module(row - 2, column - 2, word, 0), module(row - 2, column - 1, word, 1), module(row - 1, column - 2, word, 2), module(row - 1, column - 1, word, 3);
        module(row - 1, column, word, 4), module(row, column - 2, word, 5), module(row, column - 1, word, 6), module(row, column, word, 7);
    };
    const auto corner = [&](const std::array<std::pair<int, int>, 8>& at, int word) {
        for (int bit = 0; bit < 8; ++bit) module(at[static_cast<std::size_t>(bit)].first, at[static_cast<std::size_t>(bit)].second, word, bit);
    };
    int word = 0, row = 4, column = 0;
    const int R = rows, C = columns;
    do {
        if (row == R && column == 0) corner({{{R - 1, 0}, {R - 1, 1}, {R - 1, 2}, {0, C - 2}, {0, C - 1}, {1, C - 1}, {2, C - 1}, {3, C - 1}}}, word++);
        if (row == R - 2 && column == 0 && C % 4) corner({{{R - 3, 0}, {R - 2, 0}, {R - 1, 0}, {0, C - 4}, {0, C - 3}, {0, C - 2}, {0, C - 1}, {1, C - 1}}}, word++);
        if (row == R - 2 && column == 0 && C % 8 == 4) corner({{{R - 3, 0}, {R - 2, 0}, {R - 1, 0}, {0, C - 2}, {0, C - 1}, {1, C - 1}, {2, C - 1}, {3, C - 1}}}, word++);
        if (row == R + 4 && column == 2 && C % 8 == 0) corner({{{R - 1, 0}, {R - 1, C - 1}, {0, C - 3}, {0, C - 2}, {0, C - 1}, {1, C - 3}, {1, C - 2}, {1, C - 1}}}, word++);
        do {
            if (row < R && column >= 0 && place[static_cast<std::size_t>(row * C + column)] < 0) utah(row, column, word++);
            row -= 2, column += 2;
        } while (row >= 0 && column < C);
        row += 1, column += 3;
        do {
            if (row >= 0 && column < C && place[static_cast<std::size_t>(row * C + column)] < 0) utah(row, column, word++);
            row += 2, column -= 2;
        } while (row < R && column >= 0);
        row += 3, column += 1;
    } while (row < R || column < C);
    Cells cells(static_cast<std::size_t>(chosen[0]), std::vector<bool>(static_cast<std::size_t>(chosen[0])));
    for (int y = 0; y < R; ++y) {
        for (int x = 0; x < C; ++x) {
            const int bit = place[static_cast<std::size_t>(y * C + x)];
            // The two cells no codeword reaches in the lower right corner make a small chequer.
            const bool dark = bit < 0 ? (y == R - 1 && x == C - 1) || (y == R - 2 && x == C - 2) : ((data[static_cast<std::size_t>(bit / 8)] >> (7 - bit % 8)) & 1) != 0;
            cells[static_cast<std::size_t>(y + 1 + y / region * 2)][static_cast<std::size_t>(x + 1 + x / region * 2)] = dark;
        }
    }
    const int side = region + 2;
    for (int y = 0; y < chosen[0]; ++y) {
        for (int x = 0; x < chosen[0]; ++x) {
            const int inY = y % side, inX = x % side;
            bool dark;
            if (inX == 0 || inY == side - 1) dark = true;             // the solid L
            else if (inY == 0) dark = inX % 2 == 0;                     // the dashed edges
            else if (inX == side - 1) dark = inY % 2 == 1;
            else continue;
            cells[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = dark;
        }
    }
    return cells;
}

// ---- bars -------------------------------------------------------------------------------------------------------------------

const char* const kCode128[107] = {
    "212222", "222122", "222221", "121223", "121322", "131222", "122213", "122312", "132212", "221213", "221312", "231212", "112232", "122132", "122231", "113222", "123122", "123221",
    "223211", "221132", "221231", "213212", "223112", "312131", "311222", "321122", "321221", "312212", "322112", "322211", "212123", "212321", "232121", "111323", "131123", "131321",
    "112313", "132113", "132311", "211313", "231113", "231311", "112133", "112331", "132131", "113123", "113321", "133121", "313121", "211331", "231131", "213113", "213311", "213131",
    "311123", "311321", "331121", "312113", "312311", "332111", "314111", "221411", "431111", "111224", "111422", "121124", "121421", "141122", "141221", "112214", "112412", "122114",
    "122411", "142112", "142211", "241211", "221114", "413111", "241112", "134111", "111242", "121142", "121241", "114212", "124112", "124211", "411212", "421112", "421211", "212141",
    "214121", "412121", "111143", "111341", "131141", "114113", "114311", "411113", "411311", "113141", "114131", "311141", "411131", "211412", "211214", "211232", "2331112"};

std::vector<bool> code128Cells(const std::string& text) {
    if (text.empty()) throw std::invalid_argument("there is nothing to put into the code");
    std::vector<int> words;
    const auto digitsFrom = [&](std::size_t at) {
        std::size_t n = 0;
        while (at + n < text.size() && std::isdigit(static_cast<unsigned char>(text[at + n]))) ++n;
        return n;
    };
    bool pairs = digitsFrom(0) == text.size() ? text.size() % 2 == 0 && text.size() >= 2 : digitsFrom(0) >= 4;   // code C: two digits a sign
    words.push_back(pairs ? 105 : 104);
    for (std::size_t i = 0; i < text.size();) {
        if (pairs) {
            if (digitsFrom(i) >= 2) {
                words.push_back((text[i] - '0') * 10 + text[i + 1] - '0');
                i += 2;
                continue;
            }
            words.push_back(100), pairs = false;
            continue;
        }
        const std::size_t run = digitsFrom(i);
        if (run >= 6 || (run >= 4 && i + run == text.size())) {
            if (run % 2) words.push_back(text[i++] - 32);
            words.push_back(99), pairs = true;
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(text[i++]);
        if (c < 32 || c > 126) throw std::invalid_argument("Code 128 takes letters, digits and signs without accents");
        words.push_back(c - 32);
    }
    long sum = words[0];
    for (std::size_t i = 1; i < words.size(); ++i) sum += static_cast<long>(i) * words[i];
    words.push_back(static_cast<int>(sum % 103));
    words.push_back(106);
    std::vector<bool> bars;
    for (int one : words) {
        bool dark = true;
        for (const char* p = kCode128[one]; *p; ++p, dark = !dark) bars.insert(bars.end(), static_cast<std::size_t>(*p - '0'), dark);
    }
    return bars;
}

std::vector<bool> code39Cells(const std::string& text) {
    static const std::string signs = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-. $/+%*";
    static const char* const kBars[44] = {
        "nnnwwnwnn", "wnnwnnnnw", "nnwwnnnnw", "wnwwnnnnn", "nnnwwnnnw", "wnnwwnnnn", "nnwwwnnnn", "nnnwnnwnw", "wnnwnnwnn", "nnwwnnwnn", "wnnnnwnnw", "nnwnnwnnw", "wnwnnwnnn", "nnnnwwnnw", "wnnnwwnnn",
        "nnwnwwnnn", "nnnnnwwnw", "wnnnnwwnn", "nnwnnwwnn", "nnnnwwwnn", "wnnnnnnww", "nnwnnnnww", "wnwnnnnwn", "nnnnwnnww", "wnnnwnnwn", "nnwnwnnwn", "nnnnnnwww", "wnnnnnwwn", "nnwnnnwwn", "nnnnwnwwn",
        "wwnnnnnnw", "nwwnnnnnw", "wwwnnnnnn", "nwnnwnnnw", "wwnnwnnnn", "nwwnwnnnn", "nwnnnnwnw", "wwnnnnwnn", "nwwnnnwnn", "nwnwnwnnn", "nwnwnnnwn", "nwnnnwnwn", "nnnwnwnwn", "nwnnwnwnn"};
    if (text.empty()) throw std::invalid_argument("there is nothing to put into the code");
    std::string all = "*";
    for (char c : text) {
        const char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (upper == '*' || signs.find(upper) == std::string::npos) throw std::invalid_argument("Code 39 takes capital letters, digits and - . $ / + % and spaces");
        all += upper;
    }
    all += '*';
    std::vector<bool> bars;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (i > 0) bars.push_back(false);
        bool dark = true;
        for (const char* p = kBars[signs.find(all[i])]; *p; ++p, dark = !dark) bars.insert(bars.end(), *p == 'w' ? 3 : 1, dark);
    }
    return bars;
}

}  // namespace

const char* barcodeKindName(Barcode::Kind kind) {
    switch (kind) {
        case Barcode::Kind::DataMatrix: return "datamatrix";
        case Barcode::Kind::Code128: return "code128";
        case Barcode::Kind::Code39: return "code39";
        default: return "qr";
    }
}

bool barcodeKindNamed(const std::string& name, Barcode::Kind& kind) {
    for (const Barcode::Kind one : {Barcode::Kind::Qr, Barcode::Kind::DataMatrix, Barcode::Kind::Code128, Barcode::Kind::Code39}) {
        if (name == barcodeKindName(one)) return kind = one, true;
    }
    return false;
}

Cells barcodeCells(Barcode::Kind kind, const std::string& text, int errorLevel) {
    if (text.empty()) throw std::invalid_argument("there is nothing to put into the code");
    switch (kind) {
        case Barcode::Kind::DataMatrix: return dataMatrixCells(text);
        case Barcode::Kind::Code128: return {code128Cells(text)};
        case Barcode::Kind::Code39: return {code39Cells(text)};
        default: return qrCells(text, errorLevel);
    }
}

Logo barcodeShapes(const Barcode& code, const std::string& text) {
    Cells cells = barcodeCells(code.kind, text, code.errorLevel);
    const bool bars = cells.size() == 1;
    // Printed as the ground, with the code left out of it: for a white block on a dark mask. A quiet zone is part of it.
    if (code.inverted) {
        const std::size_t quiet = bars ? 10 : code.kind == Barcode::Kind::Qr ? 4 : 1;
        const std::size_t width = cells[0].size() + 2 * quiet;
        for (std::vector<bool>& row : cells) {
            row.insert(row.begin(), quiet, false), row.insert(row.end(), quiet, false);
            row.flip();
        }
        if (!bars) cells.insert(cells.begin(), quiet, std::vector<bool>(width, true)), cells.insert(cells.end(), quiet, std::vector<bool>(width, true));
    }
    const std::size_t rows = cells.size(), columns = cells[0].size();
    const double cell = static_cast<double>(code.width) / static_cast<double>(columns), high = bars ? static_cast<double>(code.height) : cell;
    Logo logo;
    logo.width = code.width;
    logo.height = toCoord(high * static_cast<double>(rows));
    const auto x = [&](std::size_t column) { return toCoord(static_cast<double>(column) * cell - static_cast<double>(code.width) / 2); };
    const auto y = [&](std::size_t row) { return toCoord(high * static_cast<double>(rows) / 2 - static_cast<double>(row) * high); };
    // Runs of cells in a row, joined with the same run in the rows below: few shapes, none over another.
    std::vector<std::vector<bool>> done(rows, std::vector<bool>(columns));
    for (std::size_t r = 0; r < rows; ++r) {
        for (std::size_t c = 0; c < columns; ++c) {
            if (!cells[r][c] || done[r][c]) continue;
            std::size_t end = c;
            while (end < columns && cells[r][end] && !done[r][end]) ++end;
            std::size_t below = r + 1;
            const auto whole = [&](std::size_t row) {
                for (std::size_t k = c; k < end; ++k) if (!cells[row][k] || done[row][k]) return false;
                return true;
            };
            while (below < rows && whole(below)) ++below;
            for (std::size_t k = r; k < below; ++k) for (std::size_t l = c; l < end; ++l) done[k][l] = true;
            logo.shapes.push_back({{x(c), y(below)}, {x(end), y(below)}, {x(end), y(r)}, {x(c), y(r)}});
        }
    }
    return logo;
}

std::string barcodeText(const Board& board, const std::string& text) {
    std::string made;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = text.compare(at, 2, "${") == 0 ? text.find('}', at) : std::string::npos;
        if (end == std::string::npos) {
            made += text[at++];
            continue;
        }
        const std::string name = text.substr(at + 2, end - at - 2);
        const SheetInfo& sheet = board.schematic.sheet;
        made += name == "NAME" || name == "PROJECTNAME" ? board.name : name == "REVISION" ? sheet.revision : name == "DATE" ? sheet.date : name == "TITLE" ? sheet.title : name == "COMPANY" ? sheet.company : text.substr(at, end + 1 - at);
        at = end + 1;
    }
    return made;
}

namespace {

std::vector<FootprintGraphic> drawingsOf(const Board& board, Barcode& code, Point centre, double degrees) {
    code.drawn = barcodeText(board, code.text);
    const Logo logo = barcodeShapes(code, code.drawn);
    const double radians = degrees * kPi / 180, c = std::cos(radians), s = std::sin(radians);
    std::vector<FootprintGraphic> made;
    const auto put = [&](double x, double y) {
        if (code.back) x = -x;
        return Point{centre.x + toCoord(x * c - y * s), centre.y + toCoord(x * s + y * c)};
    };
    for (const std::vector<Point>& shape : logo.shapes) {
        FootprintGraphic drawing;
        drawing.kind = FootprintGraphic::Kind::Polygon;
        drawing.layer = code.layer, drawing.back = code.back, drawing.filled = true;
        for (Point p : shape) drawing.points.push_back(put(static_cast<double>(p.x), static_cast<double>(p.y)));
        made.push_back(std::move(drawing));
    }
    if (code.showText) {
        FootprintGraphic drawing;
        drawing.kind = FootprintGraphic::Kind::Text;
        drawing.layer = code.layer, drawing.back = code.back;
        drawing.text = code.drawn;
        drawing.size = code.textSize;
        drawing.width = code.textSize / 7;
        drawing.a = put(0, -static_cast<double>(logo.height) / 2 - static_cast<double>(code.textSize));
        drawing.rotation = degrees;
        made.push_back(std::move(drawing));
    }
    return made;
}

std::vector<const FootprintGraphic*> drawingsNow(const Board& board, int group) {
    std::vector<const FootprintGraphic*> found;
    for (const FootprintGraphic& drawing : board.drawings) if (group != 0 && drawing.group == group && drawing.kind == FootprintGraphic::Kind::Polygon && drawing.points.size() == 4) found.push_back(&drawing);
    return found;
}

}  // namespace

int addBarcode(Board& board, Barcode code, Point centre, double degrees) {
    std::vector<FootprintGraphic> made = drawingsOf(board, code, centre, degrees);
    if (made.empty()) throw std::invalid_argument("there is nothing to put into the code");
    code.group = board.freeGroup();
    for (FootprintGraphic& drawing : made) {
        drawing.group = code.group;
        board.drawings.push_back(std::move(drawing));
    }
    board.barcodes.push_back(code);
    return static_cast<int>(board.barcodes.size()) - 1;
}

Point barcodeCentre(const Board& board, int index) {
    const std::vector<const FootprintGraphic*> drawings = drawingsNow(board, board.barcodes[static_cast<std::size_t>(index)].group);
    Coord minX = 0, maxX = 0, minY = 0, maxY = 0;
    bool any = false;
    // Seen in its own turn, or a turned bar code would be found beside its middle.
    const double radians = barcodeAngle(board, index) * kPi / 180, c = std::cos(radians), s = std::sin(radians);
    for (const FootprintGraphic* drawing : drawings) {
        for (Point p : drawing->points) {
            const Coord x = toCoord(static_cast<double>(p.x) * c + static_cast<double>(p.y) * s), y = toCoord(static_cast<double>(p.y) * c - static_cast<double>(p.x) * s);
            minX = any ? std::min(minX, x) : x, maxX = any ? std::max(maxX, x) : x, minY = any ? std::min(minY, y) : y, maxY = any ? std::max(maxY, y) : y;
            any = true;
        }
    }
    const double x = static_cast<double>(minX + maxX) / 2, y = static_cast<double>(minY + maxY) / 2;
    return {toCoord(x * c - y * s), toCoord(x * s + y * c)};
}

double barcodeAngle(const Board& board, int index) {
    const std::vector<const FootprintGraphic*> drawings = drawingsNow(board, board.barcodes[static_cast<std::size_t>(index)].group);
    if (drawings.empty()) return 0;
    // The lower edge of a cell runs from left to right; on the back from right to left.
    const Point a = drawings[0]->points[0], b = drawings[0]->points[1];
    const double sign = drawings[0]->back ? -1 : 1;
    const double degrees = std::atan2(sign * static_cast<double>(b.y - a.y), sign * static_cast<double>(b.x - a.x)) * 180 / kPi;
    return std::round(degrees * 1000) / 1000;
}

void redrawBarcode(Board& board, int index) {
    Barcode code = board.barcodes[static_cast<std::size_t>(index)];
    const Point centre = barcodeCentre(board, index);
    const double degrees = barcodeAngle(board, index);
    std::vector<FootprintGraphic> made = drawingsOf(board, code, centre, degrees);
    std::erase_if(board.drawings, [&](const FootprintGraphic& drawing) { return drawing.group == code.group; });
    for (FootprintGraphic& drawing : made) {
        drawing.group = code.group;
        board.drawings.push_back(std::move(drawing));
    }
    board.barcodes[static_cast<std::size_t>(index)] = code;
}

void refreshBarcodes(Board& board) {
    std::erase_if(board.barcodes, [&](const Barcode& code) { return drawingsNow(board, code.group).empty(); });
    for (std::size_t i = 0; i < board.barcodes.size(); ++i) {
        Barcode& code = board.barcodes[i];
        // Flipped to the other side, or put on another layer in the window: it is so now.
        const FootprintGraphic* first = drawingsNow(board, code.group).front();
        code.back = first->back, code.layer = first->layer;
        if (barcodeText(board, code.text) == code.drawn) continue;
        try {
            redrawBarcode(board, static_cast<int>(i));
        } catch (const std::invalid_argument&) {   // too long now: it stays as it was drawn
        }
    }
}

int barcodeOfDrawing(const Board& board, int drawing) {
    if (drawing < 0 || drawing >= static_cast<int>(board.drawings.size())) return -1;
    const int group = board.drawings[static_cast<std::size_t>(drawing)].group;
    for (std::size_t i = 0; i < board.barcodes.size(); ++i) if (group != 0 && board.barcodes[i].group == group) return static_cast<int>(i);
    return -1;
}

}  // namespace ctrleda::core
