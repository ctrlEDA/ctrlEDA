// A schematic PADS Logic saved in its own form. Tables for the whole design come first, then for each sheet a list of
// tables of its own: its drawings, symbols, types of parts, parts, wires and texts. Lengths are in steps of two mils.
#include <algorithm>
#include <array>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "PadsBinary.h"

namespace ctrleda::io {

namespace {

class LogicDatabase {
public:
    explicit LogicDatabase(const std::string& bytes) : d(bytes) {
        std::size_t at = 32 + 20 * 28 + 4;
        for (std::size_t i = 1; i < 20; ++i) {
            const std::size_t list = 32 + i * 28;
            m_whole[i] = {at, u32(list + 12), u32(list + 8)};
            need(at, m_whole[i].size);
            at += m_whole[i].size;
        }
        rows(m_whole[3], 48), rows(m_whole[6], 24), rows(m_whole[7], 4), rows(m_whole[8], 88);
        for (std::uint32_t i = 0; i < m_whole[3].count; ++i) {
            Sheet sheet;
            sheet.name = words(m_whole[3].at + i * 48 + 14, 34);
            std::size_t where = at + 20 + 24 * 28;
            for (std::size_t k = 0; k < 24; ++k) {
                const std::size_t list = at + 20 + k * 28;
                sheet.tables[k] = {where, u32(list + 16), u32(list + 12)};
                need(where, sheet.tables[k].size);
                where += sheet.tables[k].size;
            }
            static constexpr std::array<std::pair<std::size_t, std::size_t>, 18> strides{{{0, 32}, {2, 80}, {3, 6}, {4, 6}, {5, 14}, {6, 108}, {7, 26}, {8, 76}, {9, 12}, {10, 24}, {11, 64}, {14, 136}, {15, 12}, {17, 44}, {18, 12}, {19, 32}, {20, 40}, {21, 8}}};
            for (const auto& [table, stride] : strides) rows(sheet.tables[table], stride);
            m_sheets.push_back(sheet);
            at = where;
        }
    }

    std::string text() {
        m_out = "*PADS-LOGIC-V9.0* DESIGN EXPORT FILE FROM PADS LOGIC\n*FIELDS*\n";
        titles();
        for (std::size_t i = 0; i < m_sheets.size(); ++i) {
            m = &m_sheets[i];
            line({"*SHT*", n(static_cast<std::int64_t>(i) + 1), m->name.empty() ? "$$$NONE" : one(m->name), "-1", "$$$NONE"});
            pieces();
            texts();
            drawings();
            decals();
            types();
            parts();
            wires();
        }
        m_out += "*END*\n";
        return std::move(m_out);
    }

private:
    struct Table { std::size_t at = 0, size = 0; std::uint32_t count = 0; };
    struct Sheet { std::string name; std::array<Table, 24> tables; };

    const std::string& d;
    std::string m_out;
    std::array<Table, 20> m_whole;
    std::vector<Sheet> m_sheets;
    const Sheet* m = nullptr;
    std::vector<std::size_t> m_firstPiece, m_firstCorner, m_firstArc;   // of each drawing; of each piece

    [[noreturn]] static void damaged() { throw std::runtime_error("The schematic of PADS cannot be read: the file is damaged"); }
    void need(std::size_t at, std::size_t count) const { if (at > d.size() || count > d.size() - at) damaged(); }
    std::uint8_t u8(std::size_t at) const { need(at, 1); return static_cast<std::uint8_t>(d[at]); }
    std::uint16_t u16(std::size_t at) const { need(at, 2); return static_cast<std::uint16_t>(u8(at) | u8(at + 1) << 8); }
    std::uint32_t u32(std::size_t at) const { need(at, 4); return u16(at) | static_cast<std::uint32_t>(u16(at + 2)) << 16; }
    std::int16_t i16(std::size_t at) const { return static_cast<std::int16_t>(u16(at)); }
    static void rows(const Table& table, std::size_t stride) { if (table.size != std::uint64_t{table.count} * stride) damaged(); }
    std::size_t row(const Table& table, std::size_t i, std::size_t stride) const { if (i >= table.count) damaged(); return table.at + i * stride; }
    const Table& t(std::size_t i) const { return m->tables[i]; }

    std::string words(std::size_t at, std::size_t most) const {
        need(at, 0);
        std::string made = d.substr(at, most);
        made.resize(std::min(made.size(), made.find('\0')));
        for (char& c : made) if (c == '\n' || c == '\r') c = ' ';
        return made;
    }
    static std::string one(std::string name) {
        for (char& c : name) if (c == ' ') c = '_';
        return name;
    }
    void line(const std::vector<std::string>& w) {
        for (std::size_t i = 0; i < w.size(); ++i) m_out += (i ? " " : "") + w[i];
        m_out += '\n';
        if (m_out.size() > d.size() * 64) damaged();   // tables that name each other's records again and again
    }
    static std::string n(std::int64_t value) { return std::to_string(value); }
    std::string place(std::size_t at) const { return n(std::int64_t{u16(at)} * 2 - 99072); }   // on the sheet
    std::string own(std::size_t at) const { return n(std::int64_t{i16(at)} * 2); }             // inside a drawing
    std::string turn(std::size_t at) const { return n(u16(at) / 10); }

    void titles() {
        const Table& all = m_whole[1];
        for (std::size_t at = all.at; at < all.at + all.size;) {
            const std::string slot = d.substr(at, std::min(d.find('\0', at), all.at + all.size) - at);
            const std::size_t mark = slot.find('\x01');
            if (slot.rfind("Field\n", 0) == 0 && mark != std::string::npos) line({"\"" + slot.substr(6, mark - 6) + "\"", slot.substr(mark + 1)});
            at += slot.size() + 1;
        }
    }

    // ---- drawings ----
    void pieces() {
        m_firstPiece.clear(), m_firstCorner.clear(), m_firstArc.clear();
        std::size_t piece = 0, corner = 0, arc = 0;
        for (std::size_t i = 0; i < t(2).count; ++i) m_firstPiece.push_back(piece), piece += u16(t(2).at + i * 80 + 42);
        for (std::size_t i = 0; i < t(3).count; ++i) {
            m_firstCorner.push_back(corner), m_firstArc.push_back(arc);
            for (std::size_t left = u16(t(3).at + i * 6 + 2); left > 0; --left, ++corner) if (i16(row(t(4), corner, 6) + 4) >= 0) ++arc;
        }
        if (piece != t(3).count || corner != t(4).count || arc != t(5).count) damaged();
    }
    void draw(std::size_t drawing) {
        static constexpr const char* kinds[] = {"OPEN", "CLOSED", "CIRCLE", "COPOPN", "COPCLS", nullptr, nullptr, "COPCIR"};
        const std::size_t count = u16(t(2).at + drawing * 80 + 42);
        for (std::size_t i = m_firstPiece[drawing]; i < m_firstPiece[drawing] + count; ++i) {
            const std::size_t at = t(3).at + i * 6, corners = u16(at + 2);
            const std::uint8_t kind = u8(at);
            std::size_t arc = m_firstArc[i];
            line({kind < std::size(kinds) && kinds[kind] ? kinds[kind] : "OPEN", n(static_cast<std::int64_t>(corners)), n(u8(at + 4)), n(u8(at + 1))});
            for (std::size_t k = 0; k < corners; ++k) {
                const std::size_t c = t(4).at + (m_firstCorner[i] + k) * 6;
                std::vector<std::string> w{own(c), own(c + 2)};
                if (i16(c + 4) >= 0) {
                    const std::size_t a = t(5).at + arc++ * 14;
                    w.insert(w.end(), {n(i16(a)), n(i16(a + 2)), own(a + 6), own(a + 8), own(a + 10), own(a + 12)});
                }
                line(w);
            }
        }
    }
    static std::size_t pieceCountAt(std::size_t drawing) { return drawing * 80 + 42; }
    // The texts of a drawing: how many, and the last of them; each knows the one before it.
    std::vector<std::size_t> textsOf(std::size_t drawing) const {
        const std::size_t at = t(2).at + drawing * 80;
        std::vector<std::size_t> made;
        std::size_t text = u16(at + 66);
        for (std::size_t left = u16(at + 64); left > 0 && text < t(0).count && made.size() < t(0).count; --left) {
            made.push_back(text);
            text = u16(t(0).at + text * 32 + 24);
        }
        std::reverse(made.begin(), made.end());
        return made;
    }
    void text(std::size_t i, bool onSheet) {
        const std::size_t at = t(0).at + i * 32;
        const std::size_t from = u32(at + 8), length = u16(at + 20);
        if (from > t(1).size || length > t(1).size - from) damaged();
        const std::string said = words(t(1).at + from, length);
        if (said.empty()) return;
        line({onSheet ? place(at + 12) : own(at + 12), onSheet ? place(at + 14) : own(at + 14), turn(at + 16), n(u16(at + 18) & 0xFF), n(u16(at + 22)), n(u8(at + 30)), "0"});
        line({said});
    }
    void texts() {
        line({"*TEXT*"});
        for (std::size_t i = 0; i < t(0).count; ++i) if (const std::size_t at = t(0).at + i * 32; u16(at + 24) == u16(at + 26)) text(i, true);
    }
    void drawings() {
        line({"*LINES*"});
        for (std::size_t i = 0; i < t(2).count; ++i) {
            const std::size_t at = t(2).at + i * 80;
            if (u8(at + 41) != 0) continue;
            const std::vector<std::size_t> said = textsOf(i);
            const std::string name = one(words(at, 38));
            line({name.empty() ? "DRAWING" : name, "LINES", place(at + 60), place(at + 62), n(u16(at + 42)), n(static_cast<std::int64_t>(said.size()))});
            draw(i);
            for (const std::size_t one : said) text(one, false);
        }
    }

    // ---- symbols and types of parts ----
    std::string decalName(std::size_t i) const { return i < t(6).count ? one(words(t(6).at + i * 108, 40)) : std::string(); }
    void decals() {
        line({"*CAEDECAL*"});
        for (std::size_t i = 0; i < t(6).count; ++i) {
            const std::size_t at = t(6).at + i * 108, drawing = u32(at + 48), pins = u8(at + 42), first = u16(at + 44);
            const std::string name = decalName(i);
            if (name.empty() || drawing >= t(2).count) continue;
            if (first + pins > t(7).count) damaged();
            const std::vector<std::size_t> said = textsOf(drawing);
            line({name, "0", "0", "100", "10", "100", "10", "0", n(u16(t(2).at + pieceCountAt(drawing))), n(static_cast<std::int64_t>(said.size())), n(static_cast<std::int64_t>(pins)), "0", "0"});
            draw(drawing);
            for (const std::size_t one : said) text(one, false);
            for (std::size_t k = first; k < first + pins; ++k) {
                const std::size_t pin = t(7).at + k * 26;
                const std::uint16_t side = u16(pin + 22), shown = u16(pin + 24);
                line({"T" + own(pin + 2), own(pin + 4), n(side & 1 ? 90 : 0), n(side >> 1 & 3), "0 0 0 0 0 0 0 0", decalName(u16(pin))});
                line({"P0 0 0 0 0 0 0 0", n(shown >> 8 & 0xC0)});
            }
            m_out += '\n';
        }
    }
    void types() {
        line({"*PARTTYPE*"});
        std::size_t signal = 0;
        for (std::size_t i = 0; i < t(8).count; ++i) {
            const std::size_t at = t(8).at + i * 76, gates = u16(at + 68), signals = u16(at + 70), names = u32(at + 60);
            const std::size_t firstGate = u32(at + 44);
            std::size_t pin = u32(at + 48);
            const std::string name = one(words(at, 44)), category = words(at + 72, 4);
            const std::size_t firstSignal = signal;
            signal += signals;
            if (signal > t(11).count || (gates && row(t(9), firstGate + gates - 1, 12) == 0)) damaged();
            line({name, category.empty() ? "UND" : category, "1", "0", "0", "0"});
            const auto gateAt = [&](std::size_t g) { return t(9).at + (firstGate + g) * 12; };
            const auto kindOf = [&](std::size_t which) { return std::string(1, static_cast<char>(u8(row(t(10), which, 24) + 21))); };
            if (!name.empty() && name[0] == '$') {
                line({name.rfind("$GND", 0) == 0 ? "GND" : name.rfind("$PWR", 0) == 0 ? "PWR" : "OFF", n(static_cast<std::int64_t>(gates))});
                for (std::size_t g = 0; g < gates; ++g) line({decalName(u16(gateAt(g))), kindOf(pin + g)});
                m_out += '\n';
                continue;
            }
            for (std::size_t g = 0; g < gates; ++g) {
                std::vector<std::string> drawn;
                const std::size_t pins = u16(gateAt(g) + 8);
                const auto take = [&](std::size_t gate) { for (std::size_t k = 0; k < 4; ++k) if (const std::string decal = decalName(u16(gateAt(gate) + k * 2)); !decal.empty()) drawn.push_back(decal); };
                take(g);
                // Of a connector the pins come first and then the drawings one of them may have.
                const bool connector = drawn.empty() && g == 0 && gates > 1 && u16(gateAt(1) + 8) == 0;
                if (connector) for (std::size_t k = 1; k < gates; ++k) take(k);
                line({connector ? "CONN" : "GATE", n(static_cast<std::int64_t>(drawn.size())), n(static_cast<std::int64_t>(pins)), "0"});
                for (const std::string& decal : drawn) line({decal});
                for (std::size_t k = 0; k < pins; ++k, ++pin) {
                    const std::size_t p = row(t(10), pin, 24), called = u32(p);
                    std::string label;
                    if (called != 0xFFFFFFFF && names + called < t(13).size) label = one(words(t(13).at + names + called, t(13).size - names - called));
                    line({one(words(p + 4, 16)), n(u8(p + 20)), kindOf(pin), label});
                }
                if (connector) break;
            }
            for (std::size_t k = firstSignal; k < signal; ++k) line({"SIGPIN", one(words(t(11).at + k * 64, 16)), one(words(t(11).at + k * 64 + 16, 48))});
            m_out += '\n';
        }
    }

    // ---- parts ----
    void parts() {
        line({"*PART*"});
        for (std::size_t i = 0; i < t(14).count; ++i) {
            const std::size_t at = t(14).at + i * 136, type = row(t(8), u16(at + 66), 76), decal = u16(at + 68), gate = u16(at + 74);
            std::vector<std::pair<std::string, std::string>> fields;
            const std::uint32_t group = u32(at + 28);
            if (group < m_whole[6].count) {
                const std::size_t of = m_whole[6].at + group * 24, first = u32(of), count = u16(of + 20);
                for (std::size_t k = 2; k < count; ++k) {   // the first two are the reference and the type
                    const std::size_t from = u32(row(m_whole[7], first + k, 4));
                    if (from >= m_whole[2].size) continue;
                    const std::string both = words(m_whole[2].at + from, m_whole[2].size - from);
                    const std::size_t mark = both.find('\x01');
                    if (mark != std::string::npos) fields.push_back({both.substr(0, mark), both.substr(mark + 1)});
                }
            }
            // Which of the drawings of its gate it has.
            std::size_t variant = 0;
            const std::size_t gates = u16(type + 68), firstGate = u32(type + 44);
            std::size_t seen = 0;
            for (std::size_t g = 0; g < gates; ++g) {
                const std::size_t own = row(t(9), firstGate + g, 12);
                const bool connector = gates > 1 && u16(own + 8) == 0;
                if (g != gate && !connector) continue;
                for (std::size_t k = 0; k < 4; ++k) if (const std::size_t one = u16(own + k * 2); one < t(6).count) { if (one == decal) variant = seen; ++seen; }
            }
            const auto stand = [&](std::size_t from, std::size_t size) { return std::vector<std::string>{own(from), own(from + 2), turn(from + 4), n(u16(from + 6) & 0xFF), n(u16(size)), "10", "0"}; };
            line({one(words(at + 94, 40)), one(words(type, 44)), place(at + 32), place(at + 34), turn(at + 36), n(u16(at + 38) & 3), "100", "10", "100", "10", "2", n(static_cast<std::int64_t>(fields.size())), "0", "0", n(static_cast<std::int64_t>(variant)), n(u8(at + 135))});
            line({"\"Default Font\""});
            line({"\"Default Font\""});
            line(stand(at + 40, at + 80));
            line({"REF-DES"});
            line(stand(at + 48, at + 82));
            line({"PART-TYPE"});
            for (const auto& [name, value] : fields) line({"\"" + name + "\"", value});
            m_out += '\n';
        }
    }

    // ---- wires ----
    std::string netName(std::uint32_t net) const { return net < m_whole[8].count ? one(words(m_whole[8].at + std::size_t{net} * 88 + 24, 56)) : std::string("$$$0"); }
    void wires() {
        // The corners of the buses come first, then those of the wires; each says where its own begin.
        std::vector<std::size_t> first;
        for (std::size_t i = 0; i < t(17).count; ++i) first.push_back(u32(t(17).at + i * 44 + 4));
        for (std::size_t i = 0; i < t(20).count; ++i) first.push_back(u32(t(20).at + i * 40 + 4));
        first.push_back(t(21).count);
        for (std::size_t i = 1; i < first.size(); ++i) if (first[i - 1] > first[i]) damaged();
        const auto corners = [&](std::size_t i) { for (std::size_t k = first[i]; k < first[i + 1]; ++k) line({place(t(21).at + k * 8 + 4), place(t(21).at + k * 8 + 6)}); };
        const auto count = [&](std::size_t i) { return n(static_cast<std::int64_t>(first[i + 1] - first[i])); };

        line({"*BUSSES*"});
        std::vector<std::string> busOf(t(19).count);   // where a wire goes into a bus
        for (std::size_t i = 0; i < t(17).count; ++i) {
            const std::size_t at = t(17).at + i * 44;
            line({"@@@B" + n(static_cast<std::int64_t>(i)), netName(u32(at + 8)), count(i)});
            corners(i);
            std::uint16_t next = u16(at + 24);
            for (std::size_t guard = 0; next >> 12 == 2 && (next & 0xFFFu) < busOf.size() && guard < busOf.size(); ++guard) {
                busOf[next & 0xFFF] = "@@@B" + n(static_cast<std::int64_t>(i));
                next = u16(t(19).at + (next & 0xFFFu) * 32 + 4);
            }
        }
        line({"*OFFPAGE REFS*"});
        for (std::size_t i = 0; i < t(19).count; ++i) {
            const std::size_t at = t(19).at + i * 32, wire = u16(at + 8), type = u16(at + 6);
            const int kind = static_cast<std::int8_t>(u8(at + 30));
            const std::string net = wire < t(20).count ? netName(u32(t(20).at + wire * 40 + 8)) : "$$$0";
            const std::string library = kind == -1 ? (busOf[i].empty() ? "@@@B0" : busOf[i]) : kind == -2 || type >= t(8).count ? "@TERM" : one(words(t(8).at + type * 76, 44));
            line({"@@@O" + n(static_cast<std::int64_t>(i)), net, library, place(at + 22), place(at + 24), turn(at + 26), n(u16(at + 28) & 3), n(kind)});
        }
        line({"*TIEDOTS*"});
        for (std::size_t i = 0; i < t(18).count; ++i) line({"@@@D" + n(static_cast<std::int64_t>(i)), place(t(18).at + i * 12 + 4), place(t(18).at + i * 12 + 6)});
        line({"*CONNECTION*"});
        std::vector<std::vector<std::size_t>> ofNet(m_whole[8].count);
        for (std::size_t i = 0; i < t(20).count; ++i) if (const std::uint32_t net = u32(t(20).at + i * 40 + 8); net < ofNet.size()) ofNet[net].push_back(i);
        for (std::size_t net = 0; net < ofNet.size(); ++net) {
            if (ofNet[net].empty()) continue;
            line({"*SIGNAL*", netName(static_cast<std::uint32_t>(net)), "0", "0"});
            for (const std::size_t wire : ofNet[net]) {
                const std::size_t at = t(20).at + wire * 40, i = t(17).count + wire;
                if (first[i] == first[i + 1]) continue;
                line({end(u16(at + 12), first[i]), end(u16(at + 14), first[i + 1] - 1), count(i), "0"});
                corners(i);
            }
        }
    }
    // What the end of a wire is on: a sign, a dot, or the pin of a part that stands there.
    std::string end(std::uint16_t handle, std::size_t corner) const {
        const std::size_t which = handle & 0xFFF, kind = handle >> 12;
        if (kind == 2) return "@@@O" + n(static_cast<std::int64_t>(which));
        if (kind == 3) return "@@@D" + n(static_cast<std::int64_t>(which));
        const std::size_t at = row(t(14), handle, 136), decal = u16(at + 68), type = row(t(8), u16(at + 66), 76);
        const std::string reference = one(words(at + 94, 40));
        if (decal >= t(6).count) return reference;
        const std::int64_t wantX = u16(t(21).at + corner * 8 + 4), wantY = u16(t(21).at + corner * 8 + 6);
        const std::size_t symbol = t(6).at + decal * 108, pins = u8(symbol + 42);
        for (std::size_t k = 0; k < pins; ++k) {
            const std::size_t pin = row(t(7), u16(symbol + 44) + k, 26);
            std::int64_t x = i16(pin + 2), y = i16(pin + 4);
            for (int turns = u16(at + 36) / 900; turns > 0 && turns < 4; --turns) x = -std::exchange(y, x);
            if (u16(at + 38) & 1) x = -x;
            if (u16(at + 38) & 2) y = -y;
            if (u16(at + 32) + x != wantX || u16(at + 34) + y != wantY) continue;
            // The pin of a part is the pin of its gate in the same place.
            std::size_t first = u32(type + 48);
            const std::size_t gates = u16(type + 68), firstGate = u32(type + 44), gate = u16(at + 74);
            const bool connector = gates > 1 && u16(row(t(9), firstGate + 1, 12) + 8) == 0;
            for (std::size_t g = 0; g < gate && g < gates && !connector; ++g) first += u16(row(t(9), firstGate + g, 12) + 8);
            if (connector) if (const std::size_t dash = reference.rfind('-'); dash != std::string::npos) return reference.substr(0, dash) + "." + reference.substr(dash + 1);
            return reference + "." + one(words(row(t(10), first + k, 24) + 4, 16));
        }
        return reference;
    }
};

}  // namespace

bool isPadsBinarySchematic(const std::string& bytes) {
    return bytes.size() > 4 && bytes[0] == 0 && static_cast<unsigned char>(bytes[1]) == 0xFE && bytes[3] == 0 && bytes[2] > 0 && bytes[2] < 0x20;
}

std::string padsSchematicAsText(const std::string& bytes) {
    if (bytes[2] != 0x0D) throw std::runtime_error("This file of PADS was saved by a version whose form is not known. Export it in PADS with File > Export, kind ASCII, and import that file");
    return LogicDatabase(bytes).text();
}

}  // namespace ctrleda::io
