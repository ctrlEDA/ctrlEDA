// A board PADS Layout saved in its own form. After a short head stands a list of tables, each with how many records it
// has and how many bytes; the tables follow in a fixed order. Many of them are rings: the first record begins before or
// behind the first byte of its table, and part of what belongs to a record stands in the one after it.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

#include "PadsBinary.h"

namespace ctrleda::io {

namespace {

class PadsDatabase {
public:
    explicit PadsDatabase(const std::string& bytes) : d(bytes) {
        m_version = u16(2);
        tables();
        const std::size_t head = 10 + (m_tables.size() - 1) * 16 + m_tables[2].count * 48;
        m_origin = {i32(head + 60), i32(head + 64)};
        m_copper = static_cast<int>(u32(head + 16));
        if (m_copper < 1 || m_copper > 64) damaged();
    }

    std::string text(const PadsNote& note) {
        m_note = &note;
        m_out = "!PADS-POWERPCB-V9.5-BASIC! DESIGN DATABASE ASCII FILE 1.0\n";
        line({"*PCB*"});
        line({"UNITS", "0"});
        line({"MAXIMUMLAYER", std::to_string(m_copper)});
        line({"*REMARK*", "PIECETYPE", "CORNERS", "WIDTH", "LINESTYLE", "LEVEL"});
        stacks();
        owners();
        decals();
        layerTable();
        nets();
        owned();
        const std::vector<Hole> holes = vias();
        viaKinds(holes);
        writeDecals();
        types();
        parts();
        routes(holes);
        drawings();
        texts();
        pours();
        misc();
        line({"*END*"});
        return std::move(m_out);
    }

private:
    struct Table {
        std::uint32_t count = 0, bytes = 0;      // as the list says
        std::size_t at = 0, size = 0;            // where it stands
        std::uint32_t records = 0;
        std::size_t stride() const { return count ? bytes / count : 0; }
    };
    struct XY { std::int64_t x = 0, y = 0; };
    struct StackRow { int layer = -2; std::uint8_t shape = 2; std::int32_t size = 0, length = 0, offset = 0, corner = 0, angle = 0; };
    struct Stack { std::vector<StackRow> rows; std::int32_t drill = 0, slot = 0, slotAngle = 0; bool plated = true; int from = 0, to = 0; };
    struct Decal {
        std::string name;
        std::uint32_t first = 0, pins = 0;
        std::map<std::uint32_t, std::uint32_t> stacks;   // of a pin, 0 for all others
    };
    struct Owner { std::string name; std::uint32_t kind = 0; std::int32_t piece = 0, vertex = 0, arc = 0, pieces = 0; XY at; };
    struct Pin { std::uint32_t part = 0, pin = 0; auto operator<=>(const Pin&) const = default; };
    struct Hole { XY at; int decal = 0; int net = -1; bool sure = false; };
    struct Layer { std::string name; int direction = 0, kind = 0; };

    const std::string& d;
    const PadsNote* m_note = nullptr;
    std::string m_out;
    unsigned m_version = 0;
    int m_copper = 2;
    XY m_origin;
    std::vector<Table> m_tables;
    std::vector<Stack> m_stacks;
    std::vector<Decal> m_decals;
    std::vector<Owner> m_owners;
    std::vector<Layer> m_layers;
    std::vector<std::string> m_nets;                      // by the place in the table, empty for what is no net
    std::vector<Pin> m_anchors;                           // one pin of each net
    std::map<Pin, int> m_pinNet;
    std::map<std::uint32_t, std::set<int>> m_nodeNets;    // nets of the joints of routes

    [[noreturn]] static void damaged() { throw std::runtime_error("The board of PADS cannot be read: the file is damaged"); }
    void note(const std::string& words) const { (*m_note)(words); }

    // ---- bytes ----
    void need(std::size_t at, std::size_t count) const { if (at > d.size() || count > d.size() - at) damaged(); }
    std::uint8_t u8(std::size_t at) const { need(at, 1); return static_cast<std::uint8_t>(d[at]); }
    std::uint16_t u16(std::size_t at) const { need(at, 2); return static_cast<std::uint16_t>(u8(at) | u8(at + 1) << 8); }
    std::uint32_t u32(std::size_t at) const { need(at, 4); return u16(at) | static_cast<std::uint32_t>(u16(at + 2)) << 16; }
    std::int32_t i32(std::size_t at) const { return static_cast<std::int32_t>(u32(at)); }
    std::int16_t i16(std::size_t at) const { return static_cast<std::int16_t>(u16(at)); }
    std::string words(std::size_t at, std::size_t most) const {
        need(at, 0);
        std::string made = d.substr(at, most);
        made.resize(std::min(made.size(), made.find('\0')));
        while (!made.empty() && made.back() == ' ') made.pop_back();
        for (const char c : made) if (static_cast<unsigned char>(c) < 0x20) return {};
        return made;
    }
    // A name as one word of the text.
    static std::string word(std::string name) {
        for (char& c : name) if (c == ' ') c = '_';
        return name;
    }
    const Table& table(std::size_t tag) const { return m_tables[tag]; }
    void framed(std::size_t tag, std::size_t stride) const { if (table(tag).bytes != std::uint64_t{table(tag).count} * stride) damaged(); }
    // The bytes of a ring, turned so that record 0 comes first.
    std::string ring(std::size_t tag, std::size_t start) const {
        const Table& t = table(tag);
        if (t.size == 0) return {};
        const std::string all = d.substr(t.at, t.size);
        start %= t.size;
        return all.substr(start) + all.substr(0, start);
    }
    static std::uint32_t at32(const std::string& from, std::size_t at) {
        if (at + 4 > from.size()) damaged();
        std::uint32_t v = 0;
        for (int i = 3; i >= 0; --i) v = v << 8 | static_cast<std::uint8_t>(from[at + static_cast<std::size_t>(i)]);
        return v;
    }
    static std::int32_t ati(const std::string& from, std::size_t at) { return static_cast<std::int32_t>(at32(from, at)); }

    // ---- where each table stands ----
    void tables() {
        const std::uint32_t count = u32(26);
        if (count < 72 || count > 200) damaged();
        need(10, std::size_t{count} * 16);
        m_tables.resize(count);
        for (std::size_t i = 0; i < count; ++i) m_tables[i].count = u32(10 + i * 16), m_tables[i].bytes = u32(14 + i * 16);
        std::uint64_t at = 6 + std::uint64_t{count} * 16;
        const auto put = [&](std::size_t tag, std::uint64_t size, std::uint32_t records) {
            if (at + size > d.size()) damaged();
            Table& t = m_tables[tag];
            t.at = static_cast<std::size_t>(at), t.size = static_cast<std::size_t>(size), t.records = records;
            at += size;
        };
        // A record has a byte at least: more of them than bytes there cannot be.
        const auto flat = [&](std::size_t tag) {
            if (m_tables[tag].count > m_tables[tag].bytes) damaged();
            put(tag, m_tables[tag].bytes, m_tables[tag].count);
        };
        for (std::size_t tag = 2; tag <= 27; ++tag) flat(tag);
        // Tables kept in pages: table 26 says how many records each page has.
        std::vector<std::size_t> paged;
        for (const std::size_t tag : {65, 66, 45, 46, 47, 48, 41, 42, 74}) if (tag < count) paged.push_back(tag);
        std::uint64_t pages = 0;
        for (const std::size_t tag : paged) pages += m_tables[tag].bytes;
        const Table& list = m_tables[26];
        if (list.bytes != std::uint64_t{list.count} * 12 || pages > list.count) damaged();
        std::size_t page = list.at + static_cast<std::size_t>(list.count - pages) * 12;
        std::map<std::size_t, std::uint32_t> held;
        for (const std::size_t tag : paged) {
            std::uint64_t records = 0;
            for (std::uint32_t i = 0; i < m_tables[tag].bytes; ++i, page += 12) records += u32(page + 8);
            if (records > d.size()) damaged();
            held[tag] = static_cast<std::uint32_t>(records);
        }
        const auto inPages = [&](std::size_t tag, std::size_t stride) { put(tag, std::uint64_t{held[tag]} * stride, held[tag]); };
        flat(29);
        inPages(41, m_version == 0x2017 ? 180 : 188);
        inPages(42, 80);
        inPages(45, m_version == 0x2017 ? 116 : 124);
        const std::size_t rule = m_version <= 0x2019 ? 32 : 40;
        inPages(46, rule);
        inPages(47, 24);
        inPages(48, m_version <= 0x2019 ? 48 : m_version <= 0x2022 ? 856 : 864);
        flat(49);
        for (std::uint32_t i = 0; i < m_tables[46].records; ++i) {
            const std::size_t one = m_tables[46].at + i * rule;
            if (u32(one) < 0x80000000 && u32(one + 4) != 0) at += 4;
        }
        for (const std::size_t tag : {51, 50, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64}) flat(tag);
        inPages(65, 28);
        inPages(66, m_version <= 0x2022 ? 28 : 280);
        flat(67);
        flat(68);
        at += 12;
        flat(69);
    }

    // ---- writing ----
    void line(const std::vector<std::string>& w) {
        for (std::size_t i = 0; i < w.size(); ++i) m_out += (i ? " " : "") + w[i];
        m_out += '\n';
        if (m_out.size() > d.size() * 64) damaged();   // tables that name each other's records again and again
    }
    static std::string n(std::int64_t value) { return std::to_string(value); }
    static std::string angle(std::int32_t raw) { return std::to_string(raw / 1800000.0); }
    std::string x(std::int64_t raw) const { return n(raw - m_origin.x); }
    std::string y(std::int64_t raw) const { return n(raw - m_origin.y); }

    // ---- pads ----
    void stacks() {
        const Table& t = table(4);
        const bool old = m_version <= 0x2021, mid = m_version == 0x2022;
        const std::size_t stride = old ? 52 : mid ? 56 : 64, turned = old ? 24 : mid ? 20 : 28;
        framed(4, stride);
        const std::size_t base = t.at - turned, rowStride = old ? 20 : 24, rowCount = table(5).count;
        framed(5, rowStride);
        // Each version keeps the same values at places of its own.
        const std::size_t width = old ? 24 : mid ? 20 : 28, corner = old ? 36 : mid ? 32 : 44, turn = old ? 40 : mid ? 40 : 48;
        const std::size_t rows = base + t.bytes + (old ? 20 : mid ? 64 : 24);
        for (std::uint32_t i = 0; i < t.count; ++i) {
            const std::size_t at = base + i * stride;
            Stack made;
            if (u8(at + turn + 8) == 0xFE) {
                StackRow main;
                main.shape = u8(at + turn + 9);
                main.size = i32(at + width), main.length = i32(at + width + 8), main.offset = i32(at + width + 12);
                if (old || mid) main.offset = 0;
                main.corner = i32(at + corner), main.angle = i32(at + turn);
                made.drill = i32(at + width + 4);
                if (m_version >= 0x2024 && made.drill > 0 && i + 1 < t.count && (u32(at + stride) & 8) != 0) made.slot = i32(at + stride + 8), made.slotAngle = i32(at + stride + 12);
                if (!old) made.from = u8(at + turn + 11), made.to = u8(at + turn + 12);
                made.rows.push_back(main);
                const std::uint32_t first = u32(at + turn + 4);
                const std::size_t count = u8(at + turn + 10);
                if (count > 0 && (count > rowCount || first > rowCount || (!mid && count > rowCount - first))) damaged();
                for (std::size_t k = 0; k < count; ++k) {
                    // The layer and the shape of a row stand in the row behind it.
                    const std::size_t row = mid ? (first + rowCount - 2 % rowCount + k) % rowCount : first + k;
                    const std::size_t from = rows + row * rowStride, named = rows + (mid ? (row + 1) % rowCount : row + 1) * rowStride;
                    const int layer = u8(named);
                    StackRow one;
                    one.layer = layer == 255 ? -1 : layer;
                    one.shape = u8(named + 1);
                    one.size = i32(from + 4), one.length = i32(from + 8);
                    if (!old) one.corner = i32(from + 16), one.angle = i32(from + 20);
                    else one.angle = i32(from + 16);
                    made.rows.push_back(one);
                }
            }
            m_stacks.push_back(std::move(made));
        }
    }
    static const char* shapeName(std::uint8_t shape) {
        static constexpr const char* names[] = {"OF", "RF", "R", "S", nullptr, nullptr, "RT", "ST", "RA", "SA"};
        return shape < 10 ? names[shape] : nullptr;
    }
    static bool spokes(std::uint8_t shape) { return shape >= 6; }

    // ---- drawings and footprints ----
    std::size_t ownerStride() const { return m_version <= 0x2022 ? 100 : 112; }
    void owners() {
        const std::size_t stride = ownerStride(), name = stride == 100 ? 32 : 44, place = stride - 24;
        framed(10, stride);
        const std::string all = ring(10, 68);
        const std::size_t count = table(10).count;
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t at = i * stride, after = (i + 1) % count * stride;
            Owner made;
            made.name = all.substr(at + name, 40);
            made.name.resize(std::min(made.name.size(), made.name.find('\0')));
            made.piece = ati(all, after + 8), made.vertex = ati(all, after + 12), made.arc = ati(all, after + 16), made.pieces = ati(all, after + 24);
            made.kind = at32(all, after + 28);
            made.at = {ati(all, at + place), ati(all, at + place + 4)};
            m_owners.push_back(std::move(made));
        }
    }
    void decals() {
        const Table& t = table(14);
        const std::size_t stride = t.stride();
        if (t.count && stride < 92) damaged();
        const bool oldest = m_version <= 0x2019;
        const std::size_t pairs = table(16).at;
        for (std::uint32_t i = 0; i < t.count; ++i) {
            const std::size_t at = t.at + i * stride;
            Decal made;
            if (u16(at + 64) == 0xFFFE) {
                made.name = words(at, 40);
                made.first = u32(at + 68), made.pins = u32(at + 72);
                if (oldest && made.first > 0) --made.first;
                if (made.pins > table(15).count || made.first > table(15).count - made.pins) damaged();
                const std::uint32_t from = u32(at + 44), count = u32(at + 88);
                if (count > table(16).count || (count > 0 && from > table(16).count)) damaged();
                made.stacks[0] = 0;
                for (std::uint32_t k = 0; k < count; ++k) {
                    const std::size_t pair = pairs + std::size_t{(from + k) % table(16).count} * 8;
                    if (u32(pair + 4) >= m_stacks.size()) damaged();
                    made.stacks[u32(pair)] = u32(pair + 4);
                }
            }
            m_decals.push_back(std::move(made));
        }
    }
    std::string pinName(const Decal& decal, std::uint32_t pin) const {   // pins count from 1
        if (pin < 1 || pin > decal.pins) return {};
        if (m_version > 0x2019) if (const std::string name = words(table(15).at + std::size_t{decal.first + pin - 1} * 36 + 20, 16); !name.empty()) return word(name);
        return std::to_string(pin);
    }

    // The pieces of a drawing: lines, circles, copper, keepouts.
    struct Shape { std::string type; int layer = 0; std::int32_t width = 0; std::string more; std::vector<std::string> corners; };
    std::vector<Shape> shapes(const Owner& owner) {
        const std::size_t stride = m_version <= 0x2024 ? 16 : 20, count = table(11).count;
        framed(11, stride);
        framed(12, 12);
        framed(13, 20);
        if (owner.pieces <= 0) return {};
        if (owner.piece < 0 || owner.vertex < 0 || static_cast<std::size_t>(owner.piece) + static_cast<std::size_t>(owner.pieces) > count) damaged();
        if (m_pieces.empty()) m_pieces = ring(11, table(11).size - (stride - 8));
        static constexpr const char* types[] = {"OPEN", "CLOSED", "CIRCLE", "COPOPN", "COPCLS", "COPCUT", "COPCCO", "COPCIR", "BRDCUT", "BRDCIR", "KPTCLS", "KPTCIR",
                                                "ARWLN1", "ARWLN2", "ARWHD1", "ARWHD2", "EXTLN1", "EXTLN2", "BASPNT"};
        std::vector<Shape> made;
        std::size_t row = static_cast<std::size_t>(owner.vertex);
        for (int i = 0; i < owner.pieces; ++i) {
            const std::size_t at = (static_cast<std::size_t>(owner.piece) + static_cast<std::size_t>(i)) * stride, after = (at / stride + 1) % count * stride;
            Shape one;
            const std::uint8_t kind = static_cast<std::uint8_t>(m_pieces[after]);
            one.layer = static_cast<std::uint8_t>(m_pieces[after + 1]);
            one.width = ati(m_pieces, at + stride - 8);
            const std::uint32_t corners = at32(m_pieces, at + stride - 4);
            if (corners > table(12).count || row > table(12).count - corners) damaged();
            if (kind < std::size(types)) one.type = types[kind];
            const std::int32_t value = ati(m_pieces, after + 4);
            if (kind >= 3 && kind <= 7 && value >= 0) one.more = n(value);
            if (kind == 10 || kind == 11) {
                static constexpr const char letters[] = "PRCVTA";
                for (std::size_t bit = 0; bit < 6; ++bit) if (value & 1 << bit) one.more += letters[bit];
            }
            for (std::uint32_t k = 0; k < corners; ++k, ++row) {
                const std::size_t c = table(12).at + row * 12;
                std::string text = n(i32(c)) + " " + n(i32(c + 4));
                if (const std::int32_t arc = i32(c + 8); arc >= 0) {
                    const std::int64_t which = std::int64_t{owner.arc} + arc;
                    if (which < 0 || which >= table(13).count) damaged();
                    const std::size_t a = table(13).at + static_cast<std::size_t>(which) * 20;
                    text += " " + n(i16(a + 16)) + " " + n(i16(a + 18));
                    for (int v = 0; v < 4; ++v) text += " " + n(i32(a + static_cast<std::size_t>(v) * 4));
                }
                one.corners.push_back(std::move(text));
            }
            if (!one.type.empty()) made.push_back(std::move(one));
        }
        return made;
    }
    std::string m_pieces;
    void write(const Shape& shape) {
        line({shape.type, n(static_cast<std::int64_t>(shape.corners.size())), n(shape.width), "0", n(shape.layer), shape.more});
        for (const std::string& corner : shape.corners) line({corner});
    }

    void writeDecals() {
        line({"*PARTDECAL*"});
        std::map<std::string, const Owner*> drawn;
        for (const Owner& owner : m_owners) if ((owner.kind & 0xFFFF) == 2) drawn.emplace(owner.name, &owner);
        for (const Decal& decal : m_decals) {
            if (decal.name.empty()) continue;
            const auto owner = drawn.find(decal.name);
            const std::vector<Shape> pieces = owner == drawn.end() ? std::vector<Shape>{} : shapes(*owner->second);
            const std::vector<std::string> texts = owner == drawn.end() ? std::vector<std::string>{} : textsOf(static_cast<std::size_t>(owner->second - m_owners.data()));
            const std::vector<std::pair<std::uint32_t, std::uint32_t>> pads(decal.stacks.begin(), decal.stacks.end());
            line({word(decal.name), "I", "0", "0", n(static_cast<std::int64_t>(pieces.size())), n(decal.pins), n(static_cast<std::int64_t>(pads.size())), n(static_cast<std::int64_t>(texts.size() / 3)), "0"});
            for (const Shape& piece : pieces) write(piece);
            for (const std::string& text : texts) line({text});
            for (std::uint32_t pin = 1; pin <= decal.pins; ++pin) {
                const bool oldest = m_version <= 0x2019;
                const std::size_t at = table(15).at + (oldest ? 20 : 0) + std::size_t{decal.first + pin - 1} * (oldest ? 20 : 36);
                const std::string x = n(i32(at)), y = n(i32(at + 4));
                line({"T" + x, y, x, y, pinName(decal, pin)});
            }
            for (const auto& [pin, stack] : pads) writeStack("PAD " + n(pin), stack < m_stacks.size() ? m_stacks[stack] : Stack{});
        }
    }
    void writeStack(const std::string& head, const Stack& stack) {
        std::vector<const StackRow*> rows;
        for (const StackRow& row : stack.rows) if (shapeName(row.shape) && !spokes(row.shape)) rows.push_back(&row);
        line({head, n(static_cast<std::int64_t>(rows.size()))});
        for (const StackRow* row : rows) {
            const std::string shape = shapeName(row->shape);
            std::vector<std::string> w{n(row->layer), n(row->size), shape};
            if (shape == "OF" || shape == "RF") w.insert(w.end(), {angle(row->angle), n(row->length), n(row->offset)});
            if (shape == "RF") w.push_back(n(row->corner));
            if (shape == "S") w.push_back(n(row->corner));
            w.push_back(n(row->layer == -2 ? stack.drill : 0));
            if (row->layer == -2 && stack.slot > 0) w.insert(w.end(), {"P", angle(stack.slotAngle), n(stack.slot)});
            line(w);
        }
    }

    // ---- parts ----
    std::size_t partStride() const { return m_version <= 0x2022 ? 96 : 112; }
    std::size_t partAt(std::size_t i) const { return table(22).at - 44 + i * partStride(); }
    // The footprint of a part, and the name of its type: both stand in the record behind it.
    int decalOf(std::size_t part, std::string* type = nullptr) const {
        const std::size_t after = partAt(part + 1);
        const Table& types = table(17);
        if (partStride() == 96) {
            const int decal = i32(after + 24);
            const std::uint32_t which = u32(after + 20);
            if (type && which < types.count && types.stride() == 208) *type = words(types.at - 44 + std::size_t{which} * 208 + 44, 36);
            return decal >= 0 && decal < static_cast<int>(m_decals.size()) ? decal : -1;
        }
        const std::uint32_t which = u32(after + 4);
        if (which >= types.count || types.stride() != 224) return -1;
        const std::size_t at = types.at - 44 + std::size_t{which} * 224;
        if (type) *type = words(at + 44, 36);
        std::vector<std::int32_t> decals;
        for (std::size_t slot = at + 96; slot + 8 <= at + 224; slot += 8) {
            if (i32(slot) < 0 || i32(slot + 4) != i32(slot)) break;
            decals.push_back(i32(slot));
        }
        int decal = decals.empty() ? -1 : decals.front();
        if (const std::size_t other = u8(after + 17); other < decals.size()) decal = decals[other];
        if ((u8(after + 16) & 0x10) != 0 && u32(after + 8) < m_decals.size()) decal = i32(after + 8);
        return decal >= 0 && decal < static_cast<int>(m_decals.size()) ? decal : -1;
    }
    std::map<std::string, std::vector<std::string>> m_typePins;
    std::string partName(std::size_t part) const { return part < table(22).count ? word(words(partAt(part) + 44, 16)) : std::string(); }

    // Names of the pins of a type of part, where they are others than those of the footprint.
    void types() {
        line({"*PARTTYPE*"});
        const Table &t = table(17), &names = table(21);
        if (partStride() != 112 || t.stride() != 224 || names.stride() != 16) return;
        for (std::uint32_t i = 0; i < t.count; ++i) {
            const std::size_t at = t.at - 44 + std::size_t{i} * 224;
            const std::uint32_t first = u32(at + 224 + 12), count = u32(at + 88);   // where its names begin stands in the record behind it
            const std::string name = words(at + 44, 36);
            if (name.empty() || count == 0 || first > names.count || count > names.count - first) continue;
            std::vector<std::string> pins;
            for (std::uint32_t k = 0; k < count; ++k) pins.push_back(word(words(names.at + std::size_t{first + k} * 16, 16)));
            if (std::any_of(pins.begin(), pins.end(), [](const std::string& pin) { return pin.empty(); })) continue;
            line({word(name), "?", "UND", "0", "0", n(count), "0", "Y"});
            line(pins);
            m_typePins[word(name)] = std::move(pins);
        }
    }

    void parts() {
        line({"*PART*"});
        const std::size_t count = table(22).count;
        if (count == 0) return;
        framed(22, partStride());
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t at = partAt(i);
            const std::string name = partName(i);
            const int decal = decalOf(i);
            if (name.empty()) continue;
            std::string type;
            decalOf(i, &type);
            const std::string shape = decal < 0 ? std::string("?") : m_decals[static_cast<std::size_t>(decal)].name;
            const std::vector<std::string> labels = labelsOf(i);
            line({name, word(type.empty() ? shape : type) + "@" + word(shape), x(i32(at + 60)), y(i32(at + 64)), angle(i32(at + 68)), (u8(partAt(i + 1) + (partStride() == 96 ? 32 : 16)) & 1) ? "G" : "U", (u8(at + 72) & 1) ? "M" : "N", "0", "-1", "0", "-1",
                  n(static_cast<std::int64_t>(labels.size() / 3))});
            for (const std::string& label : labels) line({label});
        }
    }

    // ---- texts ----
    // The size and the place of a text stand in its own record, its words, layer and kind in the one after it.
    struct Words { std::size_t place, about; };
    Words wordsAt(std::size_t i) const {
        const std::size_t stride = table(8).stride();
        return {table(8).at + i * stride, table(8).at - (stride - 36) + (i + 1) * stride};
    }
    std::string textLine(const Words& t, std::int64_t dx, std::int64_t dy) const {
        const std::uint32_t about = u32(t.about + 24);
        std::string across = "LEFT", up = "DOWN";
        if (about & 0x01000000) across = "CENTER";
        else if (about & 0x02000000) across = "RIGHT";
        if (about & 0x10000000) up = "CENTER";
        else if (about & 0x20000000) up = "UP";
        return n(i32(t.place + 8) - dx) + " " + n(i32(t.place + 12) - dy) + " " + angle(i32(t.place + 16)) + " " + n(about & 0xFF) + " " + n(i32(t.place)) + " " + n(i32(t.place + 4)) + " " + (i32(t.place + 20) ? "M" : "N") + " " + across + " " + up;
    }
    // One text leads to the next, and the last one says whose they are: of a part, of a footprint, of a drawing.
    enum : std::uint32_t { OfDrawing = 0x0A, OfFootprint = 0x0E, OfPart = 0x16 };
    std::map<std::uint32_t, std::vector<std::size_t>> m_owned;
    void owned() {
        const std::size_t count = table(8).count;
        if (count == 0) return;
        if (table(8).stride() < 64) damaged();
        const auto isNext = [&](std::uint32_t next) { return next >> 24 == 8 && (next & 0xFFFFFF) < count; };
        std::vector<std::uint32_t> next(count);
        std::vector<bool> follows(count);
        for (std::size_t i = 0; i < count; ++i) next[i] = u32(wordsAt(i).about + 12);
        for (const std::uint32_t one : next) if (isNext(one)) follows[one & 0xFFFFFF] = true;
        for (std::size_t i = 0; i < count; ++i) {
            if (follows[i] || next[i] == 0) continue;
            std::vector<std::size_t> run{i};
            while (isNext(next[run.back()]) && run.size() < count) run.push_back(next[run.back()] & 0xFFFFFF);
            std::vector<std::size_t>& into = m_owned[next[run.back()]];
            into.insert(into.end(), run.begin(), run.end());
        }
    }
    const std::vector<std::size_t>& ownedBy(std::uint32_t kind, std::size_t which) const {
        static const std::vector<std::size_t> none;
        const auto found = m_owned.find(kind << 24 | static_cast<std::uint32_t>(which));
        return found == m_owned.end() ? none : found->second;
    }
    std::uint32_t about(std::size_t text) const { return u32(wordsAt(text).about + 24); }
    std::string said(std::size_t text) const {
        const Words w = wordsAt(text);
        const std::uint32_t from = u32(w.about + 8);
        return from < table(9).size ? words(table(9).at + from, table(9).size - from) : std::string();
    }
    std::vector<std::string> labelsOf(std::size_t part) const {
        std::vector<std::string> made;
        for (const std::size_t text : ownedBy(OfPart, part)) {
            const std::uint32_t kind = about(text) >> 16 & 7;
            if (kind != 2 && kind != 3) continue;
            made.push_back((about(text) >> 16 & 0x20 ? "VALUE " : "NONE ") + textLine(wordsAt(text), 0, 0));
            made.push_back("Regular");
            made.push_back(kind == 2 ? "Ref.Des." : "Part Type");
        }
        return made;
    }
    std::vector<std::string> textsOf(std::size_t owner) const {
        std::vector<std::string> made;
        for (const std::size_t text : ownedBy(OfDrawing, owner + 1)) {
            const std::string words = said(text);
            if (!words.empty()) made.insert(made.end(), {textLine(wordsAt(text), 0, 0), "Regular", words});
        }
        return made;
    }
    void texts() {
        line({"*TEXT*"});
        for (std::size_t i = 0; i < table(8).count; ++i) {
            const Words w = wordsAt(i);
            if (u16(w.about + 4) != 0xFFFE || u32(w.about + 12) != 0 || (about(i) >> 16 & 0x3F) != 0x20 || i32(w.place) <= 0) continue;
            if (const std::string words = said(i); !words.empty()) line({textLine(w, m_origin.x, m_origin.y)}), line({"Regular"}), line({words});
        }
    }

    // ---- layers and rules ----
    void layerTable() {
        const Table& t = table(69);
        const std::size_t stride = t.stride();
        if (t.count && stride < 64) damaged();
        for (std::uint32_t i = 0; i < t.count; ++i) {
            const std::size_t at = t.at + i * stride;
            m_layers.push_back({words(at, 24), i32(at + 32), i > 0 ? i32(at - 4) : 0});
        }
    }
    void misc() {
        line({"*MISC*"});
        static constexpr const char* kinds[] = {"UNASSIGNED", "ROUTING", "DRILL", "SILK_SCREEN", "PASTE_MASK", "SOLDER_MASK", "ASSEMBLY"};
        for (std::size_t i = 1; i < m_layers.size(); ++i) {
            line({"LAYER", n(static_cast<std::int64_t>(i))});
            line({"LAYER_NAME", m_layers[i].name});
            if (m_layers[i].kind >= 0 && m_layers[i].kind < 7) line({"LAYER_TYPE", kinds[m_layers[i].kind]});
        }
        line({"RULES"});
        static constexpr const char* names[] = {"TRACK_TO_TRACK", "VIA_TO_TRACK", "VIA_TO_VIA", "PAD_TO_TRACK", "PAD_TO_VIA", "PAD_TO_PAD", "SMD_TO_TRACK", "SMD_TO_VIA", "SMD_TO_PAD", "SMD_TO_SMD",
                                                "COPPER_TO_TRACK", "COPPER_TO_VIA", "COPPER_TO_PAD", "COPPER_TO_SMD", "COPPER_TO_COPPER"};
        const std::size_t stride = m_version == 0x2017 ? 180 : 188;
        for (std::uint32_t i = 0; i < table(41).records; ++i) {
            const std::size_t at = table(41).at + i * stride;
            if (u32(at) > 64) continue;
            for (std::size_t k = 0; k < std::size(names); ++k) line({names[k], n(i32(at + 12 + k * 4))});
            static constexpr const char* edges[] = {"OUTLINE_TO_TRACK", "OUTLINE_TO_VIA", "OUTLINE_TO_PAD", "OUTLINE_TO_SMD", "OUTLINE_TO_COPPER"};
            for (std::size_t k = 0; k < std::size(edges); ++k) line({edges[k], n(i32(at + 12 + (19 + k) * 4))});
            line({"MIN_TRACK_WIDTH", n(i32(at + 12 + 33 * 4))});
            line({"REC_TRACK_WIDTH", n(i32(at + 12 + 34 * 4))});
            line({"DRILL_TO_DRILL", n(i32(at + 12 + 36 * 4))});
        }
    }

    // ---- nets ----
    void nets() {
        const Table& t = table(23);
        const bool old = m_version <= 0x2022;
        const std::size_t stride = t.stride();
        if (t.count && stride != (old ? 144u : m_version == 0x2024 ? 416u : 424u)) damaged();
        const std::size_t base = old ? t.at + 20 : t.at - 44;
        for (std::uint32_t i = 0; i < t.count; ++i) {
            const std::size_t at = base + i * stride;
            std::string name = words(at + (old ? 12 : 76), 48);
            if (name == "___Unassigned_Obstacles_") name.clear();
            m_nets.push_back(word(name));
            m_anchors.push_back(old ? Pin{u32(at), u32(at + 4)} : Pin{u32(at + 64), u32(at + 68)});
        }
        // Every connection joins two pins; the pins that hang together are one net, and each net knows one of them.
        std::map<Pin, std::size_t> known;
        std::vector<std::size_t> up;
        std::vector<Pin> pins;
        const auto of = [&](const Pin& pin) {
            const auto [found, fresh] = known.emplace(pin, up.size());
            if (fresh) up.push_back(up.size()), pins.push_back(pin);
            return found->second;
        };
        const auto root = [&](std::size_t i) { while (up[i] != i) i = up[i] = up[up[i]]; return i; };
        const Table& links = table(24);
        framed(24, 68);
        for (std::size_t i = 0; i < links.count; ++i) {
            const std::size_t at = old ? links.at + 16 + i * 68 : links.at - 36 + i * 68;
            const Pin a = old ? Pin{u32(at + 8), u32(at + 16)} : Pin{u32(at + 60), u32(at + 68)}, b = old ? Pin{u32(at + 12), u32(at + 20)} : Pin{u32(at + 64), u32(at + 72)};
            const std::size_t from = root(of(a)), to = root(of(b));
            up[from] = to;
        }
        const auto better = [&](int now, int other) { return m_nets[static_cast<std::size_t>(now)].rfind("$$$", 0) == 0 && m_nets[static_cast<std::size_t>(other)].rfind("$$$", 0) != 0; };
        std::map<std::size_t, int> net;
        for (std::size_t i = 0; i < m_nets.size(); ++i) {
            if (m_nets[i].empty() || m_anchors[i].pin == 0) continue;
            const auto [found, fresh] = net.emplace(root(of(m_anchors[i])), static_cast<int>(i));
            if (!fresh && better(found->second, static_cast<int>(i))) found->second = static_cast<int>(i);
        }
        for (std::size_t i = 0; i < pins.size(); ++i) if (const auto found = net.find(root(i)); found != net.end()) m_pinNet[pins[i]] = found->second;
    }

    // ---- routes ----
    // Which net each joint of the routes belongs to.
    std::map<std::uint32_t, int> jointNets() const {
        std::map<std::uint32_t, int> made;
        const Table& t = table(49);
        std::size_t at = t.at;
        const std::size_t end = t.at + t.size;
        std::vector<std::pair<std::uint32_t, std::size_t>> found;
        std::size_t signal = 0;
        for (; at + 4 <= end; ++signal) {
            for (int side = 0; side < 2; ++side) {
                if (at + 4 > end) damaged();
                std::uint32_t count = u32(at);
                at += 4;
                for (; count > 0; --count) {
                    if (at + 8 > end) damaged();
                    const std::uint32_t object = u32(at), values = u32(at + 4);
                    at += 8;
                    if (values > (end - at) / 4) damaged();
                    at += std::size_t{values} * 4;
                    if (side == 0 && object >> 24 == 0x3C) found.push_back({object & 0xFFFFFF, signal});
                }
            }
        }
        // Some files count the place kept for obstacles without a net, some do not.
        std::vector<int> real;
        for (std::size_t i = 0; i < m_nets.size(); ++i) if (!m_nets[i].empty()) real.push_back(static_cast<int>(i));
        for (const auto& [joint, which] : found) {
            const int net = signal == m_nets.size() ? static_cast<int>(which) : which < real.size() ? real[which] : -1;
            if (net >= 0 && !m_nets[static_cast<std::size_t>(net)].empty()) made.emplace(joint, net);
        }
        return made;
    }
    std::vector<Hole> vias() {
        const Table& t = table(60);
        std::vector<Hole> made;
        if (t.count == 0) return made;
        const std::size_t stride = t.stride();
        if (stride < 31) damaged();
        const std::map<std::uint32_t, int> nets = jointNets();
        std::map<std::pair<std::int64_t, std::int64_t>, std::size_t> placed;
        for (std::uint32_t i = 0; i < t.count; ++i) {
            const std::size_t at = t.at + i * stride, kind = at + 27;
            const auto found = nets.find(i);
            if (found != nets.end() && u32(at + 8) != 0) m_nodeNets[u32(at + 8)].insert(found->second);
            if (kind + 6 > d.size() || u8(kind) != 0x0E || u8(kind + 4) != 0x17 || (u8(kind + 5) & 2) == 0) continue;
            Hole hole;
            hole.at = {i32(at), i32(at + 4)};
            hole.decal = u8(kind - 3);
            hole.sure = found != nets.end();
            if (hole.sure) hole.net = found->second;
            else if (const std::size_t net = u16(kind + 1); net < m_nets.size() && !m_nets[net].empty()) hole.net = static_cast<int>(net);
            const auto [there, fresh] = placed.emplace(std::pair{hole.at.x, hole.at.y}, made.size());
            if (fresh) made.push_back(hole);
            else if (hole.sure && !made[there->second].sure) made[there->second] = hole;
        }
        return made;
    }
    void viaKinds(const std::vector<Hole>& holes) {
        line({"*VIA*"});
        std::set<int> used;
        for (const Hole& hole : holes) used.insert(hole.decal);
        for (const int which : used) {
            if (which >= static_cast<int>(m_decals.size())) continue;
            const Decal& decal = m_decals[static_cast<std::size_t>(which)];
            auto found = decal.stacks.find(1);
            if (found == decal.stacks.end()) found = decal.stacks.find(0);
            if (decal.name.empty() || found == decal.stacks.end() || found->second >= m_stacks.size()) continue;
            const Stack& stack = m_stacks[found->second];
            std::vector<const StackRow*> rows;
            for (const StackRow& row : stack.rows) if (shapeName(row.shape)) rows.push_back(&row);
            line({word(decal.name), n(stack.drill), n(static_cast<std::int64_t>(rows.size())), n(stack.from), n(stack.to)});
            for (const StackRow* row : rows) line({n(row->layer), n(row->size), shapeName(row->shape)});
        }
    }
    // The nets of a piece of a route: those of the nearest joints its node leads to.
    int netOfNode(std::size_t from, const std::vector<std::vector<std::size_t>>& links, const std::vector<std::uint32_t>& handles) const {
        std::set<std::size_t> seen{from};
        std::vector<std::size_t> edge{from};
        while (!edge.empty()) {
            std::set<int> nets;
            std::vector<std::size_t> next;
            for (const std::size_t node : edge) {
                if (const auto found = m_nodeNets.find(handles[node]); found != m_nodeNets.end()) nets.insert(found->second.begin(), found->second.end());
                for (const std::size_t other : links[node]) if (seen.insert(other).second) next.push_back(other);
            }
            if (!nets.empty()) return nets.size() == 1 ? *nets.begin() : -1;
            edge = std::move(next);
        }
        return -1;
    }
    void routes(const std::vector<Hole>& holes) {
        std::vector<std::vector<std::string>> rows(m_nets.size());
        int lost = 0;
        copper(rows, lost);
        for (const Hole& hole : holes) {
            if (hole.net < 0 || hole.decal >= static_cast<int>(m_decals.size())) { ++lost; continue; }
            rows[static_cast<std::size_t>(hole.net)].push_back(x(hole.at.x) + " " + y(hole.at.y) + " 65 0 0 " + word(m_decals[static_cast<std::size_t>(hole.decal)].name));
        }
        line({"*ROUTE*"});
        std::map<int, std::set<std::string>> pins;
        for (const auto& [pin, net] : m_pinNet) {
            const std::string part = partName(pin.part);
            std::string type;
            const int decal = pin.part < table(22).count ? decalOf(pin.part, &type) : -1;
            if (part.empty() || decal < 0) continue;
            std::string name = pinName(m_decals[static_cast<std::size_t>(decal)], pin.pin);
            if (const auto called = m_typePins.find(word(type)); called != m_typePins.end() && pin.pin >= 1 && pin.pin <= called->second.size()) name = called->second[pin.pin - 1];
            if (!name.empty()) pins[net].insert(part + "." + name);
        }
        for (std::size_t i = 0; i < m_nets.size(); ++i) {
            if (m_nets[i].empty()) continue;
            line({"*SIGNAL*", m_nets[i], "0", "-2"});
            for (const std::string& pin : pins[static_cast<int>(i)]) line({pin});
            for (const std::string& row : rows[i]) line({row});
        }
        if (lost) note("Tracks and vias whose net the file does not say were left out.");
    }
    void copper(std::vector<std::vector<std::string>>& rows, int& lost) {
        const Table& t = table(62);
        if (t.count == 0) return;
        const std::size_t stride = t.stride();
        if (stride != 36 && stride != 48) damaged();
        framed(62, stride);
        framed(63, 2);
        framed(64, 12);
        // The nodes of the routes, by the number other tables call them.
        const Table &control = table(25), &pageList = table(26), &nodes = table(61);
        std::array<std::size_t, 4> groups{};
        for (std::size_t i = 0; i < 4; ++i) groups[i] = u16(control.at + 180 + i * 2);
        const std::size_t firstPage = groups[0] + groups[1] + groups[2];
        if (groups[3] == 0 || firstPage + groups[3] > pageList.count) damaged();
        std::vector<std::uint32_t> handles;
        std::map<std::uint32_t, std::size_t> byHandle;
        for (std::size_t page = 0; page < groups[3]; ++page) {
            const std::size_t at = pageList.at + (firstPage + page) * 12;
            const std::size_t live = page + 1 < groups[3] ? u32(at + 20) : nodes.count - std::min<std::size_t>(nodes.count, handles.size());
            if (live > nodes.count - std::min<std::size_t>(nodes.count, handles.size())) damaged();
            for (std::size_t i = 0; i < live; ++i) {
                handles.push_back(static_cast<std::uint32_t>(u32(at) + i * 56));
                byHandle.emplace(handles.back(), handles.size() - 1);
            }
        }
        std::vector<std::vector<std::size_t>> links(handles.size());
        for (std::size_t i = 0; i < handles.size(); ++i) {
            for (const std::size_t field : {0, 4}) if (const auto found = byHandle.find(u32(nodes.at + i * 12 + field)); found != byHandle.end()) links[found->second].push_back(i);
        }
        // Layer after layer the nodes that carry copper, in the order of the pieces.
        std::vector<std::pair<int, std::size_t>> carried;
        std::size_t handle = 0;
        for (std::size_t layer = 0; layer < table(27).count; ++layer) {
            const int copperLayer = layer < table(63).count ? u16(table(63).at + layer * 2) + 1 : static_cast<int>(layer) + 1;
            for (std::uint32_t left = u32(table(27).at + layer * 4); left > 0; --left, ++handle) {
                if (handle >= table(29).count) damaged();
                const auto found = byHandle.find(u32(table(29).at + handle * 4));
                if (found != byHandle.end() && (u32(nodes.at + found->second * 12 + 8) & 0x00800000)) carried.push_back({copperLayer, found->second});
            }
        }
        if (carried.size() != t.count) damaged();
        const std::string all = ring(62, 32);
        const std::size_t cells = table(64).count;
        std::size_t cell = 0;
        for (std::size_t i = 0; i < t.count; ++i) {
            const std::size_t at = (i + t.count - 1) % t.count * stride;
            const std::int64_t width = std::int64_t{ati(all, at + (stride == 36 ? 8 : 20))} * 4;
            const std::uint32_t kind = at32(all, at + (stride == 36 ? 20 : 32)), count = at32(all, at + (stride == 36 ? 24 : 36));
            if (count > cells - cell) damaged();
            const std::size_t first = cell;
            cell += count;
            if (width <= 0 || (kind & 0x1000)) continue;   // jumpers and holes
            const auto [layer, node] = carried[i];
            const bool upright = layer < static_cast<int>(m_layers.size()) && m_layers[static_cast<std::size_t>(layer)].direction == 1;
            // A cell is two points on one line across the way the layer runs; an arc is where it begins, the two corners of
            // the box round its circle with the angles, and where it ends.
            const auto point = [&](std::size_t k, std::size_t field) {
                const std::size_t c = table(64).at + k * 12;
                return upright ? XY{i32(c + field), i32(c + 4)} : XY{i32(c + 4), i32(c + field)};
            };
            const bool bent = (kind & 0x100) != 0 && count >= 4;
            std::vector<XY> run;
            for (std::size_t k = first; k < cell && !bent; ++k) {
                for (const std::size_t field : {0, 8}) {
                    const XY p = point(k, field);
                    if (run.empty() || run.back().x != p.x || run.back().y != p.y) run.push_back(p);
                }
            }
            if (bent) run = {point(first, 0), point(cell - 1, 0)};
            if (run.size() < 2) continue;
            const int net = netOfNode(node, links, handles);
            if (net < 0) { ++lost; continue; }
            std::vector<std::string>& into = rows[static_cast<std::size_t>(net)];
            for (std::size_t k = 0; k < run.size(); ++k) into.push_back(x(run[k].x) + " " + y(run[k].y) + " " + n(k + 1 < run.size() ? layer : 65) + " " + n(width) + " 0");
            if (bent) {
                const XY low = point(first + 1, 0), high = point(first + 2, 0);
                into.insert(into.end() - 1, x((low.x + high.x) / 2) + " " + y((low.y + high.y) / 2) + " " + n(layer) + " " + n(width) + " 0 " + (i32(table(64).at + (first + 2) * 12 + 8) < 0 ? "CW" : "CCW"));
            }
        }
    }

    // ---- what is drawn on the board ----
    void drawings() {
        line({"*LINES*"});
        for (const Owner& owner : m_owners) {
            const std::uint32_t kind = owner.kind & 0xFFFF;
            const char* type = kind == 0 ? "LINES" : kind == 1 ? "BOARD" : kind == 3 ? "COPPER" : kind == 8 ? "COPCUT" : kind == 10 ? "KEEPOUT" : nullptr;
            if (!type || owner.name.empty()) continue;
            const std::vector<Shape> pieces = shapes(owner);
            const std::vector<std::string> texts = textsOf(static_cast<std::size_t>(&owner - m_owners.data()));
            if (pieces.empty() && texts.empty()) continue;
            line({word(owner.name), type, x(owner.at.x), y(owner.at.y), n(static_cast<std::int64_t>(pieces.size())), n(owner.kind >> 16), n(static_cast<std::int64_t>(texts.size() / 3))});
            for (const Shape& piece : pieces) write(piece);
            for (const std::string& text : texts) line({text});
        }
    }
    void pours() {
        line({"*POUR*"});
        framed(52, 88);
        framed(53, 16);
        framed(54, 8);
        framed(55, 16);
        for (std::uint32_t i = 0; i < table(52).count; ++i) {
            const std::size_t at = table(52).at + i * 88;
            const std::string name = words(at + 70, 14);
            if (u8(at + 87) != 0x32 || name.rfind("POR", 0) != 0) continue;
            const std::uint32_t net = u32(at + 12), pieces = u32(at + 64);
            std::size_t piece = u32(at), corner = u32(at + 4), arc = u32(at + 8);
            if (pieces > table(53).count || piece > table(53).count - pieces) damaged();
            line({name, "POUROUT", x(i32(at + 24)), y(i32(at + 28)), n(pieces), "0", name, net < m_nets.size() && !m_nets[net].empty() ? m_nets[net] : "-1", "-1", "0", n(u16(at + 68) >> 8)});
            for (std::uint32_t k = 0; k < pieces; ++k, ++piece) {
                const std::size_t head = table(53).at + piece * 16;
                const std::uint32_t corners = u32(head), arcs = u32(head + 4);
                const std::uint8_t kind = u8(head + 12);
                if (corners > table(54).count || corner > table(54).count - corners || arcs > table(55).count || arc > table(55).count - arcs) damaged();
                line({kind == 0x33 ? "CIRCLE" : kind == 0x32 ? "POLY" : kind == 0x34 ? "SEG" : "POCUT", n(corners), n(arcs), n(i32(head + 8)), n(u8(head + 13))});
                for (std::uint32_t c = 0; c < corners; ++c, ++corner) {
                    line({n(i32(table(54).at + corner * 8)), n(i32(table(54).at + corner * 8 + 4))});
                    for (std::uint32_t a = 0; a < arcs; ++a) {
                        const std::size_t bend = table(55).at + (arc + a) * 16;
                        if (u32(bend + 8) == c) line({n(i32(bend)), n(i32(bend + 4)), n(i16(bend + 12)), n(i16(bend + 14))});
                    }
                }
                arc += arcs;
            }
        }
    }
};

}  // namespace

bool isPadsBinaryBoard(const std::string& bytes) {
    if (bytes.size() < 4 || bytes[0] != 0 || static_cast<unsigned char>(bytes[1]) != 0xFF || bytes[3] != 0x20) return false;
    return bytes[2] >= 0x10 && bytes[2] < 0x40;
}

std::string padsBoardAsText(const std::string& bytes, const PadsNote& note) {
    const char version = bytes[2];
    if (version != 0x17 && version != 0x19 && version != 0x21 && version != 0x22 && (version < 0x24 || version > 0x27)) throw std::runtime_error("This file of PADS was saved by a version whose form is not known. Export it in PADS with File > Export, kind ASCII, and import that file");
    return PadsDatabase(bytes).text(note);
}

}  // namespace ctrleda::io
