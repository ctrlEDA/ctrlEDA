// Files as PADS keeps them for itself, made here byte by byte: a small board in the form of PADS Layout VX.2 and in the
// older one of version 9, and a schematic of PADS Logic.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pads_binary {

struct Record {
    std::string bytes;
    explicit Record(std::size_t size) : bytes(size, '\0') {}
    Record& u8(std::size_t at, unsigned value) { bytes.at(at) = static_cast<char>(value); return *this; }
    Record& u16(std::size_t at, unsigned value) { return u8(at, value & 0xFF).u8(at + 1, value >> 8 & 0xFF); }
    Record& u32(std::size_t at, std::int64_t value) { return u16(at, static_cast<unsigned>(value & 0xFFFF)).u16(at + 2, static_cast<unsigned>(value >> 16 & 0xFFFF)); }
    Record& text(std::size_t at, const std::string& words) { bytes.replace(at, words.size(), words); return *this; }
};
inline std::string joined(const std::vector<Record>& records) {
    std::string all;
    for (const Record& one : records) all += one.bytes;
    return all;
}
inline std::string turnedLeft(const std::string& all, std::size_t by) { return all.substr(by) + all.substr(0, by); }

// R1 on the front, R2 on the back and turned; SIG with a track, an arc and a via between them, GND poured.
inline std::string board(bool old = false) {
    const std::int64_t mm = 1'500'000, ox = 100 * mm, oy = 50 * mm, degree = 1'800'000;
    struct Table { std::uint32_t count = 0, bytes = 0; std::string data; };
    std::map<int, Table> t;
    const auto put = [&](int tag, std::uint32_t count, const std::string& data) { t[tag] = {count, static_cast<std::uint32_t>(data.size()), data}; };

    put(3, 1, Record(200).u32(4, 2).u32(48, ox).u32(52, oy).bytes);
    // Pads: that of the via with rings of 0.6 mm, the inner ones of 0.7; that of the parts, 1 by 1.2 mm, turned by 90.
    const std::size_t pad = old ? 52 : 64, w = old ? 24 : 28, corner = old ? 36 : 44, turn = old ? 40 : 48;
    const auto stack = [&](std::int64_t size, std::int64_t drill, std::int64_t length, int angle, int shape, int first, int rows) {
        return Record(pad).u32(w, size).u32(w + 4, drill).u32(w + 8, length).u32(corner, 0).u32(turn, angle * degree).u32(turn + 4, first).u8(turn + 8, 0xFE).u8(turn + 9, static_cast<unsigned>(shape)).u8(turn + 10, static_cast<unsigned>(rows));
    };
    put(4, 2, turnedLeft(joined({stack(900'000, 450'000, 0, 0, 2, 0, 2), stack(mm, 0, 1'800'000, 90, 1, 2, 2)}), old ? 24 : 28));
    const std::size_t rowSize = old ? 20 : 24;
    // The layer and the shape of a row stand in the one behind it.
    const std::string rows = joined({Record(rowSize).u32(4, 900'000), Record(rowSize).u8(0, 0xFF).u8(1, 2).u32(4, 1'050'000), Record(rowSize).u8(0, 0).u8(1, 2), Record(rowSize).u8(0, 0xFF).u8(1, 2),
                                     Record(rowSize).u8(0, 0).u8(1, 2)});
    put(5, 4, rows.substr(4, 4 * rowSize));
    // Texts: "Rev A" on the board, the reference of R1, "x" of the drawing.
    const auto words = [&](std::int64_t x, std::int64_t y, std::int64_t next, std::int64_t about, std::int64_t from) {
        return Record(72).u32(0, 2 * mm).u32(4, 300'000).u32(8, x).u32(12, y).u16(36 + 4, 0xFFFE).u32(36 + 8, from).u32(36 + 12, next).u32(36 + 24, about);
    };
    put(8, 3, joined({words(ox + 2 * mm, oy + 15 * mm, 0, 0x0020001A, 0), words(mm, 2 * mm, 0x16000000, 0x0022001A, 0), words(mm, mm, 0x0A000002, 0x0020001A, 6)}));
    put(9, 8, std::string("Rev A\0x\0", 8));
    // Drawings: the edge of the board, a line on the silkscreen, a keepout, the outline of the part.
    const std::size_t owner = old ? 100 : 112, called = old ? 32 : 44, place = old ? 76 : 88;
    std::vector<Record> owners;
    const auto draw = [&](const std::string& name, std::int64_t x, std::int64_t y) { owners.push_back(Record(owner).text(called, name).u32(place, x).u32(place + 4, y)); };
    draw("DRW1", ox, oy), draw("DRW2", ox + 5 * mm, oy + 5 * mm), draw("DRW3", ox + 22 * mm, oy + 4 * mm), draw("R0603", 0, 0);
    const std::int64_t after[4][5] = {{0, 0, 0, 1, 1}, {1, 5, 0, 1, 0}, {2, 7, 1, 1, 10}, {3, 12, 1, 1, 2}};   // piece, corner, arc, pieces, kind
    for (std::size_t i = 0; i < 4; ++i) for (std::size_t k = 0; k < 5; ++k) owners[(i + 1) % 4].u32(k < 3 ? 8 + k * 4 : 24 + (k - 3) * 4, after[i][k]);
    const std::string all = joined(owners);
    put(10, 4, turnedLeft(all, all.size() - 68));
    const std::size_t piece = old ? 16 : 20;
    std::vector<Record> pieces(4, Record(piece));
    const std::int64_t drawn[4][4] = {{300'000, 5, 1, 0}, {300'000, 2, 0, 26}, {0, 5, 10, 1}, {200'000, 2, 0, 26}};   // width, corners, kind, layer
    for (std::size_t i = 0; i < 4; ++i) {
        pieces[i].u32(piece - 8, drawn[i][0]).u32(piece - 4, drawn[i][1]);
        pieces[(i + 1) % 4].u8(0, static_cast<unsigned>(drawn[i][2])).u8(1, static_cast<unsigned>(drawn[i][3])).u32(4, i == 2 ? 6 : -1);   // no tracks, no copper
    }
    put(11, 4, turnedLeft(joined(pieces), piece - 8));
    std::vector<Record> corners;
    const auto at = [&](std::int64_t x, std::int64_t y, std::int64_t arc = -1) { corners.push_back(Record(12).u32(0, x * mm).u32(4, y * mm).u32(8, arc)); };
    at(0, 0), at(30, 0), at(30, 20), at(0, 20), at(0, 0);
    at(0, 0, 0), at(2, 2);   // a quarter of a circle round (0, 2)
    at(0, 0), at(3, 0), at(3, 3), at(0, 3), at(0, 0);
    at(-1, 1), at(1, 1);
    put(12, 14, joined(corners));
    put(13, 1, Record(20).u32(0, -2 * mm).u32(4, 0).u32(8, 2 * mm).u32(12, 4 * mm).u16(16, 2700).u16(18, 900).bytes);
    // Footprints: the via and the part with its two pins.
    const auto decal = [&](const std::string& name, int first, int pins, int pair) { return Record(owner).text(0, name).u32(44, pair).u16(64, 0xFFFE).u32(68, first).u32(72, pins).u32(88, 1); };
    put(14, 2, joined({decal("STANDARDVIA", 0, 1, 0), decal("R0603", 1, 2, 1)}));
    const auto pin = [&](std::int64_t x, const std::string& name) { return Record(36).u32(0, x).text(20, name); };
    put(15, 3, joined({pin(0, "1"), pin(-mm, "1"), pin(mm, "2")}));
    put(16, 2, joined({Record(8), Record(8).u32(4, 1)}));
    const std::size_t type = old ? 208 : 224;
    Record types = Record(type).text(44, "RES10K").u32(112, 1);
    if (!old) types.u32(88, 2).u32(96, 1).u32(100, 1).u32(104, -1).u32(108, -1).u32(112, 0);
    put(17, 1, joined({types, Record(type)}).substr(44, type));
    if (!old) put(21, 2, joined({Record(16).text(0, "A"), Record(16).text(0, "B")}));
    // Parts; which footprint and whether it is fixed stand in the record behind each.
    const std::size_t part = old ? 96 : 112;
    const auto placed = [&](const std::string& name, std::int64_t x, std::int64_t y, int angle, int back, int label) {
        Record made = Record(part).text(44, name).u32(60, ox + x * mm).u32(64, oy + y * mm).u32(68, angle * degree).u32(72, back);
        if (!old) made.u32(96, label);
        return made;
    };
    std::vector<Record> parts{placed("R1", 5, 10, 0, 0, 1), placed("R2", 20, 10, 90, 1, -1), Record(part)};
    parts[2].u32(old ? 32 : 16, 1);
    if (old) parts[1].u32(24, 1), parts[2].u32(24, 1);
    put(22, 2, joined(parts).substr(44, 2 * part));
    // SIG joins R1.2 with R2.1, GND has R1.1.
    const std::size_t net = old ? 144 : 424, name = old ? 12 : 76, anchor = old ? 0 : 64;
    const std::string nets = joined({Record(net).text(name, "SIG").u32(anchor, 0).u32(anchor + 4, 2), Record(net).text(name, "GND").u32(anchor, 0).u32(anchor + 4, 1)});
    put(23, 2, old ? std::string(20, '\0') + nets.substr(0, 2 * net - 20) : nets.substr(44) + std::string(44, '\0'));
    put(24, 1, old ? std::string(16, '\0') + Record(68).u32(8, 0).u32(12, 1).u32(16, 2).u32(20, 1).bytes.substr(0, 52) : Record(136).u32(60, 0).u32(64, 1).u32(68, 2).u32(72, 1).bytes.substr(36, 68));
    // The routes: the first node is a joint and carries the track, the second hangs on it and carries the arc, the third the
    // track of the bottom.
    put(25, 1, Record(188).u16(186, 1).bytes);
    put(26, 2, joined({Record(12).u32(0, 0x1000).u32(8, 3), Record(12).u32(8, 1)}));
    put(27, 2, joined({Record(4).u32(0, 2), Record(4).u32(0, 1)}));
    put(29, 3, joined({Record(4).u32(0, 0x1000), Record(4).u32(0, 0x1000 + 56), Record(4).u32(0, 0x1000 + 112)}));
    Record rule = Record(188);
    for (std::size_t i = 0; i < 38; ++i) rule.u32(12 + i * 4, i == 34 ? 375'000 : 225'000);
    t[41] = {0, 1, rule.bytes};
    put(49, 1, joined({Record(28).u32(0, 2).u32(4, 0x3C000000).u32(8, 0).u32(12, 0x3C000001).u32(16, 1).u32(20, 0x18000000).u32(24, 0), Record(8)}));
    const std::string pours = Record(88).u32(12, 1).u32(24, ox + mm).u32(28, oy + mm).u32(64, 1).u16(68, 0x0280).text(70, "POR1").u8(87, 0x32).bytes;
    put(52, 1, pours);
    put(53, 1, Record(16).u32(0, 5).u32(4, 1).u32(8, 300'000).u8(12, 0x32).u8(13, 2).bytes);
    std::vector<Record> poured;
    for (const auto& [x, y] : std::vector<std::pair<int, int>>{{0, 0}, {28, 0}, {28, 16}, {2, 18}, {0, 16}}) poured.push_back(Record(8).u32(0, x * mm).u32(4, y * mm));
    put(54, 5, joined(poured));
    put(55, 1, Record(16).u32(0, 2 * mm).u32(4, 16 * mm).u32(8, 3).u16(12, 900).u16(14, 900).bytes);
    const std::size_t joint = old ? 48 : 64;
    put(60, 2, joined({Record(joint).u32(0, ox + 6 * mm).u32(4, oy + 10 * mm).u32(8, 0x1000).u8(27, 0x16),
                       Record(joint).u32(0, ox + 12 * mm).u32(4, oy + 12 * mm).u32(8, 0x1000 + 112).u8(24, 0).u8(27, 0x0E).u16(28, 0).u8(31, 0x17).u8(32, 0x02)}));
    put(61, 3, joined({Record(12).u32(4, 0x1000 + 56).u32(8, 0x00800000), Record(12).u32(0, 0x1000).u32(8, 0x00800000), Record(12).u32(8, 0x00800000)}));
    // Pieces of routes: the first is written last.
    const std::size_t route = old ? 36 : 48;
    const auto object = [&](std::int64_t width, int kind, int cells) { return Record(route).u32(old ? 8 : 20, width / 4).u32(old ? 20 : 32, kind).u32(old ? 24 : 36, cells); };
    const std::string objects = joined({object(300'000, 0x310, 4), object(450'000, 0, 2), object(300'000, 0, 2)});
    put(62, 3, turnedLeft(objects, objects.size() - 32));
    put(63, 2, joined({Record(2).u16(0, 0), Record(2).u16(0, 1)}));
    const auto cell = [&](std::int64_t a, std::int64_t same, std::int64_t b) { return Record(12).u32(0, a).u32(4, same).u32(8, b); };
    // On the front a cell runs along Y at one X, on the back (its way is upright) along X at one Y.
    put(64, 8, joined({cell(oy + 10 * mm, ox + 6 * mm, oy + 10 * mm), cell(oy + 10 * mm, ox + 10 * mm, oy + 10 * mm),
                       cell(oy + 10 * mm, ox + 10 * mm, oy + 10 * mm), cell(oy + 10 * mm, ox + 8 * mm, 270 * degree), cell(oy + 14 * mm, ox + 12 * mm, 90 * degree), cell(oy + 12 * mm, ox + 12 * mm, oy + 12 * mm),
                       cell(ox + 12 * mm, oy + 12 * mm, ox + 12 * mm), cell(ox + 12 * mm, oy + 9 * mm, ox + 20 * mm)}));
    const std::size_t layer = old ? 128 : 152;
    std::vector<Record> layers;
    const char* names[] = {"All", "Top", "Bottom"};
    for (std::size_t i = 0; i < 31; ++i) {
        layers.push_back(Record(layer).text(0, i < 3 ? names[i] : i == 26 ? "Silkscreen Top" : "Layer").u32(32, i == 2 ? 1 : 0));
        if (i < 2) layers.back().u32(layer - 4, 1);
        if (i == 25) layers.back().u32(layer - 4, 3);
    }
    put(69, 31, joined(layers));

    const std::uint32_t count = 75;
    std::string made = std::string("\0\xFF", 2) + (old ? "\x21\x20" : "\x27\x20") + std::string(2, '\0');
    for (std::uint32_t i = 0; i < count; ++i) made += Record(16).u32(4, i == 1 ? count : t[static_cast<int>(i)].count).u32(8, i == 1 ? count * 16 : t[static_cast<int>(i)].bytes).bytes;
    std::vector<int> order;
    for (int i = 2; i <= 27; ++i) order.push_back(i);
    for (const int tag : {29, 41, 49}) order.push_back(tag);
    for (int i = 52; i <= 64; ++i) order.push_back(i);
    for (const int tag : order) made += t[tag].data;
    return made + std::string(12, '\0') + t[69].data + std::string(64, '\0');
}

// One sheet: R1 between +5V and a sign for another sheet, a dot, a bus, a text, U1 with two gates and a hidden pin.
inline std::string schematic() {
    const auto put = [](Record& into, std::size_t at, int x, int y) { into.u16(at, static_cast<unsigned>((x + 99072) / 2)).u16(at + 2, static_cast<unsigned>((y + 99072) / 2)); };
    const auto here = [&](Record record, std::size_t at, int x, int y) { put(record, at, x, y); return record; };
    const auto pair = [](int x, int y) { return std::pair<unsigned, unsigned>{static_cast<unsigned>(x / 2) & 0xFFFF, static_cast<unsigned>(y / 2) & 0xFFFF}; };
    using Table = std::pair<std::uint32_t, std::string>;
    const auto table = [](const std::vector<Record>& records) { return Table{static_cast<std::uint32_t>(records.size()), joined(records)}; };

    // The whole design: titles, values of the parts, the sheet, groups, nets.
    std::array<Table, 20> whole;
    whole[1] = {27, std::string("Field\nTitle\x01Lamp\0Field\nQC By\x01\0", 30)};
    const std::string values = std::string("R1\0RES\0Value\x01" "10k\0", 17);
    whole[2] = {17, values};
    whole[3] = table({Record(48).u16(8, 1).text(14, "Main")});
    whole[6] = table({Record(24).u32(0, 0).u16(20, 3), Record(24)});
    whole[7] = table({Record(4), Record(4).u32(0, 3), Record(4).u32(0, 7)});
    whole[8] = table({Record(88).text(24, "+5V"), Record(88).text(24, "OUT"), Record(88).text(24, "D[0..1]")});

    std::array<Table, 24> t;
    // The first text stands alone on the sheet, the second belongs to a drawing.
    t[0] = table({here(Record(32).u32(8, 0).u16(18, 0).u16(20, 6).u16(22, 100).u8(30, 10).u16(24, 0).u16(26, 0), 12, 1000, 5000), Record(32).u32(8, 6).u16(12, 50).u16(20, 5).u16(22, 100).u16(24, 0xFFFF).u16(26, 1).u8(30, 10)});
    t[1] = {11, std::string("Hello\0Note\0", 11)};
    // Drawings: the pin, the resistor, a gate, a supply, one on the sheet.
    const auto drawing = [](const std::string& name, unsigned kind, unsigned pieces) { return Record(80).text(0, name).u8(41, kind).u16(42, pieces); };
    t[2] = table({drawing("PIN", 6, 1), drawing("RESH", 6, 1), drawing("GATEA", 6, 1), drawing("+5V", 6, 1), here(drawing("DRW1", 0, 1).u16(64, 1).u16(66, 1), 60, 2000, 6000)});
    t[3] = table({Record(6).u16(2, 2).u8(1, 255).u8(4, 10), Record(6).u8(0, 1).u16(2, 5).u8(1, 255).u8(4, 10), Record(6).u8(0, 2).u16(2, 2).u8(1, 255).u8(4, 10), Record(6).u16(2, 2).u8(1, 255).u8(4, 10), Record(6).u16(2, 2).u8(1, 255).u8(4, 10)});
    std::vector<Record> corners;
    const auto corner = [&](int x, int y, int arc = -1) { const auto [a, b] = pair(x, y); corners.push_back(Record(6).u16(0, a).u16(2, b).u16(4, static_cast<unsigned>(arc) & 0xFFFF)); };
    corner(0, 0), corner(100, 0);
    corner(100, 50), corner(300, 50), corner(300, -50), corner(100, -50), corner(100, 50);
    corner(100, 0), corner(300, 0);
    corner(0, 0), corner(0, 100);
    corner(0, 0, 0), corner(200, 200);
    t[4] = table(corners);
    t[5] = table({Record(14).u16(0, 2700).u16(2, 900).u16(6, 0xFFFF & static_cast<unsigned>(-100)).u16(8, 0).u16(10, 100).u16(12, 200)});
    const auto symbol = [](const std::string& name, unsigned pins, unsigned first, unsigned of) { return Record(108).text(0, name).u8(42, pins).u16(44, first).u32(48, of); };
    t[6] = table({symbol("PIN", 0, 0, 0), symbol("RESH", 2, 0, 1), symbol("GATEA", 2, 2, 2), symbol("+5V", 1, 4, 3)});
    const auto pin = [&](int x, int y, unsigned side) { const auto [a, b] = pair(x, y); return Record(26).u16(0, 0).u16(2, a).u16(4, b).u16(22, side); };
    t[7] = table({pin(0, 0, 0), pin(400, 0, 2), pin(0, 0, 0), pin(400, 0, 2), pin(0, 0, 0)});
    // Types: a resistor, a part of two gates with a supply that is not drawn, the signs.
    const auto type = [](const std::string& name, unsigned gate, unsigned pins, unsigned names, unsigned gates, unsigned supplies, const std::string& kind) {
        return Record(76).text(0, name).u32(44, gate).u32(48, pins).u32(60, names).u16(68, gates).u16(70, supplies).text(72, kind);
    };
    t[8] = table({type("RES", 0, 0, 0, 1, 0, "RES"), type("DUAL", 1, 2, 0, 2, 1, "TTL"), type("$PWR_SYMS", 3, 6, 0, 1, 1, "UND"), type("$OSR_SYMS", 4, 7, 0, 1, 0, "UND")});
    const auto gate = [](unsigned decal, unsigned pins) { return Record(12).u16(0, decal).u16(2, 0xFFFF).u16(4, 0xFFFF).u16(6, 0xFFFF).u16(8, pins); };
    t[9] = table({gate(1, 2), gate(2, 2), gate(2, 2), gate(3, 1), gate(0, 1)});
    const auto number = [](const std::string& name, char kind, std::int64_t called) { return Record(24).u32(0, called).text(4, name).u8(21, static_cast<unsigned char>(kind)); };
    t[10] = table({number("1", 'U', -1), number("2", 'U', -1), number("1", 'L', 0), number("2", 'S', 2), number("3", 'L', 0), number("4", 'S', 2), number("1", 'P', -1), number("1", 'S', -1)});
    t[11] = table({Record(64).text(0, "7").text(16, "GND"), Record(64).text(0, "1").text(16, "+5V")});
    t[13] = {4, std::string("A\0Y\0", 4)};
    const auto part = [&](const std::string& name, int x, int y, unsigned kind, unsigned decal, unsigned of, unsigned group) {
        return here(Record(136).text(94, name).u32(28, group).u16(66, kind).u16(68, decal).u16(74, of).u16(76, 2).u16(80, 100).u16(82, 100).u8(135, 2), 32, x, y);
    };
    t[14] = table({part("R1", 3000, 3000, 0, 1, 0, 0), part("U1-A", 5000, 3000, 1, 2, 0, 1), part("U1-B", 5000, 2000, 1, 2, 1, 1)});
    t[17] = table({Record(44).u32(4, 0).u32(8, 2).u16(24, 0xBFFF)});
    t[18] = table({here(Record(12), 4, 4000, 3000)});
    t[19] = table({here(Record(32).u16(4, 3).u16(6, 2).u16(8, 0).u8(30, 0), 22, 2000, 3000), here(Record(32).u16(4, 0).u16(6, 3).u16(8, 3).u8(30, 0), 22, 4000, 2000)});
    // Wires: +5V to R1.1, R1.2 to the dot, the dot to U1.1, the dot to the sign.
    const auto wire = [](unsigned first, unsigned net, unsigned from, unsigned to) { return Record(40).u32(4, first).u32(8, net).u16(12, from).u16(14, to); };
    t[20] = table({wire(2, 0, 0x2000, 0), wire(4, 1, 0, 0x3000), wire(6, 1, 0x3000, 1), wire(8, 1, 0x3000, 0x2001)});
    std::vector<Record> run;
    for (const auto& [x, y] : std::vector<std::pair<int, int>>{{1000, 1000}, {6000, 1000}, {2000, 3000}, {3000, 3000}, {3400, 3000}, {4000, 3000}, {4000, 3000}, {5000, 3000}, {4000, 3000}, {4000, 2000}}) run.push_back(here(Record(8), 4, x, y));
    t[21] = table(run);

    std::string made = std::string("\0\xFE\x0D\0", 4) + std::string(28, '\0'), data;
    for (const auto& [count, bytes] : whole) made += Record(28).u32(8, count).u32(12, static_cast<std::int64_t>(bytes.size())).bytes, data += bytes;
    made += std::string(4, '\0') + data + std::string(20, '\0');
    data.clear();
    for (const auto& [count, bytes] : t) made += Record(28).u32(12, count).u32(16, static_cast<std::int64_t>(bytes.size())).bytes, data += bytes;
    return made + data;
}

}  // namespace pads_binary
