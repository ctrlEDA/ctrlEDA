// The streams of a design of OrCAD Capture (.dsn): what stands in them, read into plain records. Lengths are the units
// of the file, a hundredth of an inch, Y down. The layout was found out by the authors of the importer of KiCad and of
// OpenOrCadParser and is told in KiCad's ORCAD_V2_FORMAT.md (GPL v3).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ctrleda::io::orcad {

[[noreturn]] inline void damaged() { throw std::runtime_error("The schematic of OrCAD cannot be read: the file is damaged"); }

struct Spot {
    int x = 0, y = 0;
    bool operator==(const Spot&) const = default;
};
struct Box { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };

struct Shown {   // a property written on the sheet
    std::string name;
    int x = 0, y = 0, turn = 0, font = 0, mode = 0;
    bool visible() const { return (mode >> 8) >= 1 && (mode >> 8) <= 4; }
};
struct Drawn {   // a line, a shape, a text, a picture
    enum class Kind { Rect, Line, Arc, Ellipse, Polygon, Polyline, Bezier, Text, Picture };
    Kind kind = Kind::Line;
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    Spot start, end;
    std::vector<Spot> points;
    std::string text;   // or the bytes of the picture
    int font = 0, line = 5, width = 3, fill = 1;
    bool ole = false;
};
struct Pin {
    std::string name;
    int place = -1;   // in the row of the pins of its symbol
    int bodyX = 0, bodyY = 0, x = 0, y = 0, bits = 0, type = 4;
};
struct Symbol {
    int type = 0;
    std::string name, library;
    std::vector<Drawn> drawn;
    std::vector<Pin> pins;
    Box box;
    int flags = -1;   // bit 0 names of pins shown, bit 2 numbers hidden
};
struct Device {
    std::string unit;
    std::vector<std::string> numbers;
    std::vector<bool> unused;
};
struct Package {
    std::string name, library, prefix, footprint;
    std::vector<Device> devices;
    std::map<std::string, std::string> fields;
};
struct Alias { std::string name; int x = 0, y = 0; };
struct Wire {
    std::uint32_t id = 0, net = 0;
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    bool bus = false;
    std::vector<Alias> aliases;
};
struct PlacedPin { int index = 0, x = 0, y = 0; std::uint32_t wire = 0, net = 0; };   // a negative index: marked as left open
struct Part {
    std::uint32_t id = 0;
    std::string symbol, library, package, reference, value;
    int x = 0, y = 0, turn = 0, unit = 0;   // turn: quarter turns, 4 more when mirrored
    std::map<std::string, std::string> fields;
    std::vector<Shown> shown;
    std::vector<PlacedPin> pins;
};
struct Sign {   // a supply, a port, an off-page connector, a title block, or something drawn on the sheet
    int type = 0, x = 0, y = 0, turn = 0;
    std::string symbol, name;
    Box box;
    std::map<std::string, std::string> fields;
    std::vector<Shown> shown;
    std::vector<Drawn> drawn;
};
struct Block {   // a sheet in this sheet
    std::uint32_t id = 0;
    std::string reference, child;
    int x = 0, y = 0, width = 0, height = 0;
    std::map<std::string, std::string> fields;
    struct Gate { std::string name; int type = 4, x = 0, y = 0; };
    std::vector<Gate> pins;
};
struct Entry { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };
struct Page {
    std::string name;
    std::map<std::uint32_t, std::string> nets;
    std::vector<Wire> wires;
    std::vector<Part> parts;
    std::vector<Block> blocks;
    std::vector<Sign> titles, ports, supplies, connectors, drawings;
    std::vector<Entry> entries;
};
// What one use of a folder of sheets says of its parts.
struct Scope {
    std::map<std::uint32_t, std::string> references;
    std::map<std::uint32_t, std::map<std::string, std::string>> fields;
    struct Child;
    std::vector<Child> children;
};
struct Scope::Child { std::uint32_t block = 0; std::string folder; Scope scope; };

struct Names {   // of the stream "Library"
    int major = 0, minor = 0;
    std::vector<int> fonts;             // heights
    std::vector<std::string> strings;
    std::string root;                   // the folder of the first sheet
};

// The older files (before 2003) have other heads, shorter numbers of strings and no lengths to go on by.
struct Dialect { bool old = false, first = false; };

class Reader {
public:
    Reader(const std::string& bytes, const std::vector<std::string>* strings, Dialect dialect) : m_bytes(bytes), m_end(bytes.size()), m_strings(strings), m_dialect(dialect) {}

    std::size_t at() const { return m_at; }
    bool done() const { return m_at >= m_end; }
    std::size_t left() const { return m_end - m_at; }
    void need(std::size_t size) const { if (m_at > m_end || size > m_end - m_at) damaged(); }
    void skip(std::size_t size) { need(size), m_at += size; }
    void go(std::size_t place) { if (place > m_end) damaged(); m_at = place; }
    int peek(std::size_t ahead = 0) const { return m_at + ahead < m_end ? static_cast<int>(static_cast<std::uint8_t>(m_bytes[m_at + ahead])) : -1; }
    std::uint8_t u8() { need(1); return static_cast<std::uint8_t>(m_bytes[m_at++]); }
    std::uint16_t u16() { const unsigned low = u8(); return static_cast<std::uint16_t>(low | (static_cast<unsigned>(u8()) << 8)); }
    std::uint32_t u32() { const std::uint32_t low = u16(); return low | (static_cast<std::uint32_t>(u16()) << 16); }
    int i16() { return static_cast<std::int16_t>(u16()); }
    int i32() { return static_cast<std::int32_t>(u32()); }
    std::string text() {
        const std::size_t size = u16();
        need(size + 1);
        std::string made = m_bytes.substr(m_at, size);
        m_at += size;
        if (u8() != 0) damaged();
        return made;
    }
    // How many follow: each takes a byte at least.
    int count() {
        const int n = u16();
        if (static_cast<std::size_t>(n) > left()) damaged();
        return n;
    }
    std::uint32_t string() { return m_dialect.old ? u16() : u32(); }
    std::string said(std::uint32_t index) const { return m_strings && index < m_strings->size() && !(m_dialect.old && index == 0xFFFF) ? (*m_strings)[index] : std::string(); }

    struct Head {
        int type = 0;
        std::map<std::string, std::string> fields;
        std::vector<std::size_t> stops;   // the outermost first; none in the older files
        std::size_t end() const { return stops.empty() ? 0 : stops.front(); }
    };
    Head head(int wanted = -1, int longs = -1) {
        Head made;
        made.type = peek();
        if (made.type < 0 || (wanted >= 0 && made.type != wanted)) damaged();
        const std::size_t start = m_at;
        std::vector<std::uint32_t> sizes;
        if (!m_dialect.old) {
            const int many = longs > 0 ? longs : longsOf(made.type);
            if (many == 0) damaged();
            for (int i = 0; i < many; ++i) {
                if (u8() != made.type) damaged();
                sizes.push_back(u32());
                if (u32() != 0) damaged();
            }
        }
        if (u8() != made.type) damaged();
        const int fields = i16();
        if (fields > 1000 && m_dialect.old) damaged();
        for (int i = 0; i < fields; ++i) {
            const std::uint32_t name = string(), value = string();
            if (const std::string key = said(name); !key.empty()) made.fields[key] = said(value);
        }
        if (!m_dialect.old) {
            preamble();
            skip(u32());
            for (std::size_t i = 0; i < sizes.size(); ++i) {
                const std::size_t stop = start + 9 * i + 9 + sizes[i];
                if (stop < m_at || stop > m_end) damaged();
                made.stops.push_back(stop);
            }
        }
        return made;
    }

    // A thing that ends where its head says, whatever of it was read; `use` reads it.
    template <typename Use>
    void thing(Use use, int wanted = -1) {
        const Deeper deeper(*this);
        const Head h = head(wanted);
        const std::size_t end = h.end(), outer = m_end;
        if (end > 0) m_end = end;
        try {
            use(h);
        } catch (const std::runtime_error&) {
            m_end = outer;
            if (end == 0) throw;   // nothing says where the next one begins
            ++lost;
        }
        m_end = outer;
        if (end > 0) go(end);
    }
    int lost = 0;   // things that could not be read and were passed over

    bool old() const { return m_dialect.old; }

    // ---- what the streams are made of ----

    std::vector<Shown> shown() {
        std::vector<Shown> all;
        for (int i = count(); i > 0; --i) thing([&](const Head& h) {
            if (h.type != 39) { unknown(h); return; }
            Shown one;
            one.name = said(string());
            one.x = i16(), one.y = i16();
            const int font = u16();
            one.font = font & 0x3FFF, one.turn = font >> 14;
            if (m_dialect.first) skip(2), one.mode = 0x100;
            else skip(1), one.mode = u16(), skip(1);
            all.push_back(one);
        });
        return all;
    }

    Symbol symbol(const Head& h, bool pins) {
        Symbol made;
        made.type = h.type, made.name = text(), made.library = text();
        skip(4);
        const int many = count();
        for (int i = 0; i < many; ++i) {
            drawn(made.drawn, 0, 0);
            if (i + 1 < many && !m_dialect.old && left() >= 8 && m_bytes.compare(m_at, 8, std::string(8, '\0')) == 0) skip(8);
        }
        const auto box = [&] { made.box.x1 = i16(), made.box.y1 = i16(), made.box.x2 = i16(), made.box.y2 = i16(); };
        if (m_dialect.old) {
            if (pins || !m_dialect.first) box();
        } else {
            std::size_t stop = 0;   // the box stands right before the next one
            for (const std::size_t one : h.stops) if (one > m_at && (stop == 0 || one < stop)) stop = one;
            if (stop > 0) {
                if (stop - m_at >= 8) go(stop - 8), box();
                else go(stop);
            }
        }
        if (!pins) return made;
        for (int i = 0, all = count(); i < all; ++i) {
            if (peek() == 0) { skip(1); continue; }   // an empty place
            thing([&](const Head& p) {
                if (p.type != 26 && p.type != 27) damaged();
                Pin pin;
                pin.name = text(), pin.place = i, pin.bodyX = i32(), pin.bodyY = i32(), pin.x = i32(), pin.y = i32(), pin.bits = u16();
                skip(2);
                const std::uint32_t type = u32();
                pin.type = type <= 7 ? static_cast<int>(type) : 4;
                if (m_dialect.old) skip(4), shown();
                made.pins.push_back(pin);
            });
        }
        shown();
        if (h.type == 24) {
            if (!m_dialect.old && (h.stops.size() < 2 || m_at != h.stops[1] || m_at >= h.end())) return made;
            text(), text(), text(), text();
            made.flags = u16();
        }
        return made;
    }

    Package package(const Head& h) {
        Package made;
        made.name = text(), made.library = text(), made.prefix = text(), text(), made.footprint = text();
        for (int i = count(); i > 0; --i) thing([&](const Head&) {
            Device device;
            device.unit = text(), text();
            for (int p = count(); p > 0; --p) {
                if (peek() == 0xFF && peek(1) == 0xFF) { skip(2), device.numbers.emplace_back(), device.unused.push_back(true); continue; }
                device.numbers.push_back(text());
                device.unused.push_back((u8() & 0x80) != 0);
            }
            made.devices.push_back(std::move(device));
        }, 32);
        made.fields = h.fields;
        return made;
    }

private:
    const std::string& m_bytes;
    std::size_t m_at = 0, m_end = 0;
    const std::vector<std::string>* m_strings;
    Dialect m_dialect;
    int m_deep = 0;
    struct Deeper {
        Reader& reader;
        explicit Deeper(Reader& r) : reader(r) { if (++r.m_deep > 60) { --r.m_deep; damaged(); } }
        ~Deeper() { --reader.m_deep; }
        Deeper(const Deeper&) = delete;
        Deeper& operator=(const Deeper&) = delete;
    };

    void preamble() { if (u8() != 0xFF || u8() != 0xE4 || u8() != 0x5C || u8() != 0x39) damaged(); }
    void unknown(const Head&) const { if (m_dialect.old) damaged(); }
    static int longsOf(int type) {
        switch (type) {
            case 9: case 66: case 67: case 68: case 69: case 82: case 91: return 1;
            case 2: case 6: case 12: case 23: case 31: case 65: case 77: return 3;
            case 13: case 33: case 34: case 35: case 64: case 75: case 76: return 4;
            case 24: return 5;
            case 10: case 16: case 17: case 20: case 21: case 26: case 27: case 29: case 32: case 37: case 38: case 39: case 48: case 49:
            case 55: case 56: case 57: case 58: case 59: case 60: case 61: case 62: case 88: case 89: return 2;
            default: return 0;
        }
    }

    // One drawing; `dx`, `dy`: of the group it is in.
    void drawn(std::vector<Drawn>& into, int dx, int dy) {
        const int type = u8();
        if (type == 48) { group(into, dx, dy); return; }
        if (!m_dialect.old && u8() != type) damaged();
        one(into, type, dx, dy);
    }
    void group(std::vector<Drawn>& into, int dx, int dy) {
        const Deeper deeper(*this);
        std::size_t end = 0;
        if (m_dialect.old) {
            if (u8() != 48) damaged();
            const int fields = i16();
            skip(4 * static_cast<std::size_t>(std::max(0, fields)));
        } else {
            end = head(48, 1).end();
        }
        const int x = dx + i16(), y = dy + i16();
        for (int i = count(); i > 0; --i) {
            const int type = u8();
            if (u8() != 0) damaged();
            if (type == 48) { group(into, x, y); continue; }
            if (!m_dialect.old && u8() != type) damaged();
            one(into, type, x, y);
        }
        text();
        if (end > m_at) go(end);
    }
    void one(std::vector<Drawn>& into, int type, int dx, int dy) {
        std::size_t start = m_at, size = 0, end = 0;
        if (!m_dialect.old) {
            size = u32();
            if (size > m_end - start || u32() != 0) damaged();
            end = start + size;
        }
        Drawn made;
        const auto corners = [&] { made.x1 = dx + i32(), made.y1 = dy + i32(), made.x2 = dx + i32(), made.y2 = dy + i32(); };
        const auto spot = [&] { Spot p; p.x = dx + i32(), p.y = dy + i32(); return p; };
        switch (type) {
            case 40: case 43: made.kind = type == 40 ? Drawn::Kind::Rect : Drawn::Kind::Ellipse; corners(), made.line = i32(), made.width = i32(), made.fill = i32(), skip(4); break;
            case 41: corners(), made.line = i32(), made.width = i32(); break;
            case 42: made.kind = Drawn::Kind::Arc; corners(), made.start = spot(), made.end = spot(), made.line = i32(), made.width = i32(); break;
            case 44: case 45: case 87:
                made.kind = type == 44 ? Drawn::Kind::Polygon : type == 45 ? Drawn::Kind::Polyline : Drawn::Kind::Bezier;
                made.line = i32(), made.width = i32();
                if (type == 44) made.fill = i32(), skip(4);
                for (int i = count(); i > 0; --i) { Spot p; p.y = dy + i16(), p.x = dx + i16(); made.points.push_back(p); }
                break;
            case 46: made.kind = Drawn::Kind::Text; corners(), skip(8), made.font = u16(), skip(2), made.text = text(); break;
            case 47: {
                made.kind = Drawn::Kind::Picture;
                corners(), skip(16);
                const std::size_t bytes = u32();
                need(bytes);
                made.text = m_bytes.substr(m_at, bytes), m_at += bytes;
                break;
            }
            case 90:
                if (m_dialect.old) damaged();
                made.kind = Drawn::Kind::Picture, made.ole = true;
                corners(), skip(16);
                if (end < m_at) damaged();
                made.text = m_bytes.substr(m_at, end - m_at), m_at = end;
                break;
            default: damaged();
        }
        into.push_back(std::move(made));
        if (m_dialect.old) return;
        // The length counts itself or not, in one file both ways; only a text has more behind it.
        if (type == 46) go(m_end - start - size >= 8 ? end + 8 : end);
        else if (m_at != end && m_at != end + 8) damaged();
        if (peek() == 0xFF && peek(1) == 0xE4 && peek(2) == 0x5C && peek(3) == 0x39) skip(4), skip(u32());
    }
};

inline void skipPageSettings(Reader& in) { in.skip(24 + 12 + 2 + 4 + 2 + 8 + 48 + 24 + 32); }

inline Names readNames(const std::string& bytes) {
    Reader in(bytes, nullptr, {});
    Names made;
    in.skip(32);
    made.major = in.u16(), made.minor = in.u16();
    in.skip(12);
    for (int i = in.u16(); i > 1; --i) made.fonts.push_back(std::abs(in.i32())), in.skip(56);
    in.skip(2 * static_cast<std::size_t>(made.major >= 2 ? in.u16() : 17));
    in.skip(8);
    for (int i = 0; i < 8; ++i) in.text();
    skipPageSettings(in);
    const std::uint32_t count = made.major < 3 ? in.u16() : in.u32();
    if (count > in.left()) damaged();
    for (std::uint32_t i = 0; i < count; ++i) made.strings.push_back(in.text());
    try {
        for (int i = in.u16(); i > 0; --i) in.text(), in.text();
        in.skip(8);
        made.root = in.text();
    } catch (const std::runtime_error&) {}   // not in every file
    return made;
}

using Symbols = std::map<std::string, std::vector<Symbol>>;
using Packages = std::map<std::string, std::vector<Package>>;

// The symbols and packages the design keeps. What was read before an error stays; false when there was one.
inline bool readCache(const std::string& bytes, const Names& names, Symbols& symbols, Packages& packages) {
    const bool old = names.major < 3;
    Reader in(bytes, &names.strings, {old, false});
    try {
        if (in.u16() != 0) damaged();
        for (int section = 0; section < 4; ++section) {
            for (int groups = in.count(); groups > 0; --groups) {
                in.text();
                for (int all = in.count(); all > 0; --all) {
                    in.text(), in.skip(8);
                    const int type = in.u8();
                    in.skip(1);
                    in.thing([&](const Reader::Head& h) {
                        if (type == 31) {
                            Package made = in.package(h);
                            packages[made.name].push_back(std::move(made));
                        } else if (type == 6) {
                            in.text(), in.text();
                            for (int i = in.count(); i > 0; --i) in.text();
                        } else {
                            Symbol made = in.symbol(h, true);
                            if (!made.name.empty()) symbols[made.name].push_back(std::move(made));
                        }
                    }, type);
                }
            }
        }
    } catch (const std::runtime_error&) {
        return false;
    }
    return in.lost == 0;
}

// A part changed in the design has a stream of its own.
inline void readPackage(const std::string& bytes, const Names& names, Symbols& symbols, Packages& packages) {
    bool framed = names.major >= 3 && bytes.size() >= 11;
    if (framed) {
        Reader look(bytes, nullptr, {});
        look.skip(3);
        const std::uint32_t size = look.u32();
        framed = look.u32() == 0 && size <= bytes.size() - 11;
    }
    Reader in(bytes, &names.strings, {!framed, names.major < 2});
    for (int cells = in.count(); cells > 0; --cells) {
        in.thing([&](const Reader::Head&) { in.text(), in.text(); for (int i = in.count(); i > 0; --i) in.text(); }, 6);
        for (int all = in.count(); all > 0; --all) in.thing([&](const Reader::Head& h) {
            Symbol made = in.symbol(h, true);
            if (!made.name.empty()) symbols[made.name].push_back(std::move(made));
        }, 24);
    }
    in.thing([&](const Reader::Head& h) { Package made = in.package(h); packages[made.name].push_back(std::move(made)); }, 31);
}

inline Sign readSign(Reader& in, const Reader::Head& h) {
    Sign made;
    made.type = h.type, made.fields = h.fields;
    made.name = in.said(in.string());
    in.string();
    if (in.old()) in.skip(4);
    made.symbol = in.text();
    in.skip(4);
    made.y = in.i16(), made.x = in.i16(), made.box.y2 = in.i16(), made.box.x2 = in.i16(), made.box.x1 = in.i16(), made.box.y1 = in.i16();
    in.skip(1);
    made.turn = in.u8() & 7;
    in.skip(2);
    made.shown = in.shown();
    if (in.u8() == 2) in.thing([&](const Reader::Head& inner) { made.drawn = in.symbol(inner, false).drawn; }, 2);
    if (in.old() && h.type == 23) in.skip(9);
    if (in.old() && h.type == 65) in.skip(12);
    if (in.old() && h.type == 77) in.text(), in.text(), in.text();
    return made;
}

inline PlacedPin readPlacedPin(Reader& in) {
    PlacedPin pin;
    pin.index = in.i16(), pin.x = in.i16(), pin.y = in.i16(), pin.wire = in.u32(), pin.net = in.u32();
    in.shown();
    return pin;
}

// Where a point of a symbol lies on the sheet. Turned about the box of the symbol, which then stands again at `base`.
inline Spot placed(int turn, const Box& box, Spot base, Spot p) {
    static const int way[8][6] = {{0, 0, 1, 0, 0, 1}, {0, 1, 0, 1, -1, 0}, {1, 2, -1, 0, 0, -1}, {2, 0, 0, -1, 1, 0}, {1, 0, -1, 0, 0, 1}, {0, 0, 0, 1, 1, 0}, {0, 2, 1, 0, 0, -1}, {2, 1, 0, -1, -1, 0}};
    const int* w = way[turn & 7];
    const int size[3] = {0, box.x2 - box.x1, box.y2 - box.y1};
    return {base.x + size[w[0]] + w[2] * p.x + w[3] * p.y, base.y + size[w[1]] + w[4] * p.x + w[5] * p.y};
}

inline Page readPage(const std::string& bytes, const Names& names, int& lost) {
    Reader in(bytes, &names.strings, {names.major < 3, names.major < 2});
    in.head(10);
    Page page;
    page.name = in.text();
    in.text();
    skipPageSettings(in);
    const auto signs = [&](std::vector<Sign>& into, int behind = 0) {
        for (int i = in.count(); i > 0; --i) in.thing([&](const Reader::Head& h) { into.push_back(readSign(in, h)); }), in.skip(static_cast<std::size_t>(behind));
    };
    signs(page.titles);
    if (in.old()) {
        for (int i = in.count(); i > 0; --i) in.skip(4), in.text();
        for (int i = in.count(); i > 0; --i) in.skip(4), in.text(), in.skip(4 * static_cast<std::size_t>(in.count()));
    } else {
        for (int i = in.count(); i > 0; --i) in.skip(13), in.text(), in.skip(16);
        for (int i = in.count(); i > 0; --i) in.skip(13), in.text(), in.skip(16), in.skip(4 * static_cast<std::size_t>(in.count()));
    }
    for (int i = in.count(); i > 0; --i) {
        std::string name = in.text();
        page.nets[in.u32()] = std::move(name);
    }
    for (int i = in.count(); i > 0; --i) in.thing([&](const Reader::Head& h) {
        if (h.type != 20 && h.type != 21) damaged();
        Wire wire;
        wire.bus = h.type == 21, wire.id = in.u32(), wire.net = in.u32();
        in.skip(4);
        wire.x1 = in.i32(), wire.y1 = in.i32(), wire.x2 = in.i32(), wire.y2 = in.i32();
        in.skip(1);
        for (int k = in.count(); k > 0; --k) in.thing([&](const Reader::Head&) {
            Alias alias;
            alias.x = in.i32(), alias.y = in.i32();
            in.skip(12);
            alias.name = in.text();
            wire.aliases.push_back(alias);
        }, 49);
        in.shown();
        page.wires.push_back(std::move(wire));
    });
    for (int i = in.count(); i > 0; --i) in.thing([&](const Reader::Head& h) {
        if (h.type == 13) {
            Part part;
            part.fields = h.fields;
            in.string();
            part.library = in.said(in.string());
            if (in.old()) in.skip(4);
            part.symbol = in.text(), part.id = in.u32();
            in.skip(8);
            part.x = in.i16(), part.y = in.i16();
            in.skip(1);
            part.turn = in.u8() & 7;
            in.skip(2);
            part.shown = in.shown();
            in.skip(1);
            part.reference = in.text(), part.value = in.said(in.string());
            in.skip(in.old() ? 6 : 10);
            for (int k = in.count(); k > 0; --k) in.thing([&](const Reader::Head&) { part.pins.push_back(readPlacedPin(in)); });
            part.package = in.text(), part.unit = in.u16();
            page.parts.push_back(std::move(part));
            return;
        }
        if (h.type != 12) damaged();
        Block block;
        block.fields = h.fields;
        in.string(), in.string();
        if (in.old()) in.skip(4);
        in.text();
        block.id = in.u32();
        in.skip(8);
        block.x = in.i16(), block.y = in.i16();
        in.skip(1);
        const int turn = in.u8() & 7;
        in.skip(2);
        in.shown();
        if (in.u8() != 24) damaged();
        Symbol face;
        if (in.old()) {
            face = in.symbol(in.head(24), true);
            // What the face ends with is a part of the block here.
            block.reference = in.text();
            in.string(), in.string();
            block.fields["Implementation"] = in.said(in.string());
            in.string();
        } else {
            in.thing([&](const Reader::Head& inner) { face = in.symbol(inner, true); }, 24);
            std::vector<std::size_t> stops = h.stops;
            std::sort(stops.begin(), stops.end());
            if (stops.size() >= 2 && stops[stops.size() - 2] >= in.at()) in.go(stops[stops.size() - 2]);
            block.reference = in.text();
            in.skip(14);
        }
        block.width = face.box.x2 - face.box.x1, block.height = face.box.y2 - face.box.y1;
        if (turn & 1) std::swap(block.width, block.height);
        std::vector<PlacedPin> pins;
        for (int k = in.count(); k > 0; --k) in.thing([&](const Reader::Head&) { pins.push_back(readPlacedPin(in)); });
        const bool same = std::all_of(pins.begin(), pins.end(), [&](const PlacedPin& p) { return p.x == pins[0].x && p.y == pins[0].y; });
        for (std::size_t k = 0; k < pins.size(); ++k) {
            const int place = pins[k].index != 0 ? std::abs(pins[k].index) - 1 : static_cast<int>(k);
            const auto known = std::find_if(face.pins.begin(), face.pins.end(), [&](const Pin& one) { return one.place == place; });
            if (known == face.pins.end()) continue;
            Spot p{pins[k].x, pins[k].y};
            if (same && pins.size() > 1) p = placed(turn, face.box, {block.x, block.y}, {known->x - face.box.x1, known->y - face.box.y1});
            block.pins.push_back({known->name, known->type, p.x, p.y});
        }
        page.blocks.push_back(std::move(block));
    });
    signs(page.ports);
    signs(page.supplies, 5);
    signs(page.connectors, 5);
    std::vector<Sign> marks;   // of the rule check
    signs(marks);
    for (int i = in.count(); i > 0; --i) in.thing([&](const Reader::Head&) {
        in.skip(4);
        Entry entry;
        entry.x1 = in.i32(), entry.y1 = in.i32(), entry.x2 = in.i32(), entry.y2 = in.i32();
        in.skip(8);
        page.entries.push_back(entry);
    }, 29);
    signs(page.drawings);
    lost += in.lost;
    return page;
}

inline std::vector<std::string> readPageOrder(const std::string& bytes, const Names& names) {
    Reader in(bytes, nullptr, {names.major < 3, names.major < 2});
    in.head(names.major < 3 ? -1 : 9);
    in.text(), in.skip(4);
    std::vector<std::string> all;
    for (int i = in.count(); i > 0; --i) all.push_back(in.text());
    std::reverse(all.begin(), all.end());
    return all;
}

// The parts as they are used: a sheet that is there twice has references of its own each time.
class Uses {
public:
    Uses(const std::string& bytes, const Names& names) : m_in(bytes, &names.strings, {names.major < 3, names.major < 2}) {}
    Scope read() {
        if (!m_in.old()) {   // a tree begins with the head of the view, without the short one; else there is none
            if (m_in.left() < 9 || m_in.peek() != 0x42 || m_in.peek(5) != 0 || m_in.peek(6) != 0 || m_in.peek(7) != 0 || m_in.peek(8) != 0) return {};
            m_in.skip(9);
        }
        m_in.text(), m_in.skip(m_in.old() ? 5 : 7);
        for (int i = m_in.count(); i > 0; --i) m_in.head(0x44, 1), m_in.skip(4), m_in.text();
        return scope(0);
    }

private:
    Reader m_in;
    bool startsPin(std::size_t ahead) const {
        const int type = m_in.peek(ahead);
        if (type != 0x43 && type != 0x44 && type != 0x45) return false;
        if (m_in.old()) return m_in.peek(ahead + 1) == 0 && m_in.peek(ahead + 2) == 0;
        for (std::size_t i = 5; i < 9; ++i) if (m_in.peek(ahead + i) != 0) return false;
        return true;
    }
    // The pin of an interface gives its name in place of its number.
    bool namedPin() const {
        const int low = m_in.peek(), high = m_in.peek(1);
        if (low < 0 || high < 0 || startsPin(2) || startsPin(4)) return false;
        const std::size_t size = static_cast<std::size_t>(low | (high << 8));
        if (size == 0 || size + 3 > m_in.left() || m_in.peek(2 + size) != 0) return false;
        for (std::size_t i = 0; i < size; ++i) if (const int c = m_in.peek(2 + i); c < 0x20 || c == 0x7F) return false;
        return true;
    }
    Scope scope(int deep) {
        if (deep > 40) damaged();
        Scope made;
        for (int i = m_in.count(); i > 0; --i) m_in.head(0x43, 1), m_in.skip(4), m_in.text();
        for (int i = m_in.count(); i > 0; --i) m_in.head(0x52, 1), m_in.skip(8);
        if (!m_in.old()) {
            for (std::uint32_t i = m_in.u32(); i > 0; --i) m_in.head(0x5B, 1), m_in.skip(8);
            if (m_in.peek() == 0xFF && m_in.peek(1) == 0xE4) m_in.skip(4), m_in.skip(m_in.u32());
        }
        for (int i = m_in.count(); i > 0; --i) {
            const Reader::Head h = m_in.head(0x42, 1);
            m_in.skip(4);
            const std::uint32_t id = m_in.u32();
            if (!m_in.old()) { if (m_in.u8() != 0x42) damaged(); m_in.skip(8); }
            const std::string folder = m_in.text(), reference = m_in.text();
            m_in.string();
            for (int p = m_in.count(); p > 0; --p) {
                m_in.head(-1, 1), m_in.skip(4);
                if (namedPin()) m_in.text();
                else m_in.skip(2);
            }
            Scope inner = scope(deep + 1);
            if (!folder.empty()) made.children.push_back({id, folder, std::move(inner)});
            else {
                if (!reference.empty()) made.references[id] = reference;
                if (!h.fields.empty()) made.fields[id] = h.fields;
            }
        }
        return made;
    }
};

}  // namespace ctrleda::io::orcad
