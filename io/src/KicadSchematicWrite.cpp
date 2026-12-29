// The schematic as .kicad_sch files, one for each sheet; a sheet drawn more than once is one file.
#include <algorithm>
#include <functional>
#include <sstream>

#include "KicadWrite.h"
#include "ctrleda/core/Directives.h"
#include "ctrleda/core/OutlineFont.h"
#include "ctrleda/core/PinSwap.h"
#include "ctrleda/core/SchEdit.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/core/StrokeFont.h"

namespace ctrleda::io::kicad {

using namespace core;

namespace {

constexpr const char* kImplicit = "IMPLICIT";   // the tie of a hidden supply pin to the net of its name

// "/" in a name divides sheets in KiCad; one that belongs to the name is written as a word.
std::string netText(const std::string& name) {
    std::string made;
    for (char c : name) c == '/' ? made += "{slash}" : made += c;
    return made;
}
std::string plainName(const std::string& name) { return name.rfind(kTopSheetNet, 0) == 0 ? name.substr(std::string(kTopSheetNet).size()) : name; }

bool onLine(Point a, Point b, Point p) {
    return crossOf(a, b, p) == 0 && p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) && p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}
bool inside(const SchWire& wire, Point p) { return !(wire.a == p) && !(wire.b == p) && onLine(wire.a, wire.b, p); }

// Which sheets lie in which file, and by which ways each file is used.
struct Use {
    const Schematic* sheet;
    std::string path;    // "/<the top sheet>/<a box>/..." by their numbers
    std::string name;    // "/", "/power/"
    int page = 0;
};
struct SheetFile {
    std::string file;
    std::vector<Use> uses;
};

class SchematicWriter {
public:
    SchematicWriter(const Board& board, Out& out, std::map<std::string, std::string>& files, std::map<std::string, Placed>& parts)
        : m_board(board), m_root(board.schematic), m_out(out), m_files(files), m_parts(parts) {
        m_notPlaced = directivesOf(m_root, findSchematicNets(m_root)).notPlaced;
    }

    void write() {
        m_everywhere = namesEverywhere(m_root);
        m_top = uuid("sheet");
        m_taken.insert(m_out.project + ".kicad_sch");
        m_sheets.push_back({m_out.project + ".kicad_sch", {}});
        collect(m_root, 0, "/" + m_top, "/");
        for (std::size_t i = 0; i < m_sheets.size(); ++i) m_files[m_sheets[i].file] = sheet(i);
        if (!m_root.frame.lines.empty() || !m_root.frame.texts.empty()) m_out.note("The frame of the sheets is that of KiCad; what stands in the title block came along.");
    }

private:
    // ---- which file is which sheet ----
    void collect(const Schematic& sheet, std::size_t file, const std::string& path, const std::string& name) {
        m_sheets[file].uses.push_back({&sheet, path, name, ++m_pages});
        for (std::size_t i = 0; i < sheet.boxes.size(); ++i) {
            const SchSheetBox& box = sheet.boxes[i];
            const std::string& drawn = box.copyOf.empty() ? box.name : box.copyOf;
            const auto shared = box.drawing.empty() ? m_shared.end() : m_shared.find(box.drawing);
            const auto [known, first] = m_fileOf.try_emplace({file, drawn}, shared != m_shared.end() ? shared->second : m_sheets.size());
            const std::size_t below = known->second;
            const bool isNew = first && shared == m_shared.end();
            if (isNew && !box.drawing.empty()) m_shared[box.drawing] = below;
            if (isNew) {
                std::string stem;
                for (char c : drawn) stem += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || static_cast<unsigned char>(c) >= 128 ? c : '_';
                if (stem.empty()) stem = "sheet";
                std::string made = stem + ".kicad_sch";
                // Some systems hold "Power" and "power" for one file.
                const auto small = [](std::string text) { for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return text; };
                for (int n = 2; !m_taken.insert(small(made)).second || made == m_out.project + ".kicad_sch"; ++n) made = stem + "_" + std::to_string(n) + ".kicad_sch";
                m_sheets.push_back({made, {}});
            }
            if (i < sheet.children.size()) collect(sheet.children[i], below, path + "/" + boxId(file, box), name + netText(box.name) + "/");
        }
    }
    std::string boxId(std::size_t file, const SchSheetBox& box) const { return uuid(m_sheets[file].file + ".box." + box.name); }

    // ---- small things ----
    Point at(Point p) const { return {p.x + m_x, m_y - p.y}; }
    std::string xy(Point p) const { const Point there = at(p); return mm(there.x) + " " + mm(there.y); }
    std::string id(const std::string& what) const {
        const std::string number = uuid(m_sheets[m_file].file + "." + what);
        return m_out.version >= 8 ? " (uuid \"" + number + "\")" : " (uuid " + number + ")";
    }
    std::string flag(const char* word, bool since) const { return Out::flag(word, since); }

    static std::string paint(const std::string& colour) {
        if (colour.size() != 7 || colour[0] != '#') return " (color 0 0 0 0)";
        std::string made = " (color";
        for (int i = 0; i < 3; ++i) made += " " + std::to_string(std::stoi(colour.substr(static_cast<std::size_t>(1 + 2 * i), 2), nullptr, 16));
        return made + " 1)";
    }
    static std::string stroke(Coord width, SymbolGraphic::Stroke kind, const std::string& colour, SymbolGraphic::Stroke usual = SymbolGraphic::Stroke::Solid) {
        if (kind == SymbolGraphic::Stroke::Default) kind = usual;
        const char* type = kind == SymbolGraphic::Stroke::Dashed ? "dash" : kind == SymbolGraphic::Stroke::Dotted ? "dot" : usual == SymbolGraphic::Stroke::Default ? "default" : "solid";
        return " (stroke (width " + mm(width) + ") (type " + type + ")" + (colour.empty() ? "" : paint(colour)) + ")";
    }
    std::string effects(double size, const std::string& justify = {}, bool hidden = false, bool bold = false, bool italic = false) const {
        const bool yes = m_out.version >= 8;
        std::string made = " (effects (font (size " + number(size) + " " + number(size) + ")";
        if (bold) made += flag("bold", yes);
        if (italic) made += flag("italic", yes);
        made += ")";
        if (!justify.empty()) made += " (justify " + justify + ")";
        if (hidden) made += flag("hide", yes);
        return made + ")";
    }

    // ---- the symbols a sheet uses ----
    struct Library {
        struct Variant {
            std::string name, head;
            std::map<int, std::string> units;
        };
        std::map<std::string, std::vector<Variant>> byName;
    };

    std::string symbolGraphic(const SymbolGraphic& g) const {
        const std::string line = stroke(g.width > 0 ? g.width : fromMm(0.254), g.stroke, g.colour, SymbolGraphic::Stroke::Default);
        const std::string fill = std::string(" (fill (type ") + (g.filled ? "outline" : "background") + ")))\n", open = " (fill (type " + std::string(g.filled ? "outline" : "none") + ")))\n";
        const auto p = [](Point q) { return mm(q.x) + " " + mm(q.y); };
        switch (g.kind) {
            case SymbolGraphic::Kind::Line: return "        (polyline (pts (xy " + p(g.a) + ") (xy " + p(g.b) + "))" + line + " (fill (type none)))\n";
            case SymbolGraphic::Kind::Rect: return "        (rectangle (start " + p(g.a) + ") (end " + p(g.b) + ")" + line + fill;
            case SymbolGraphic::Kind::Circle: return "        (circle (center " + p(g.a) + ") (radius " + mm(g.radius) + ")" + line + open;
            case SymbolGraphic::Kind::Arc: return "        (arc (start " + p(g.a) + ") (mid " + p(arcMiddle(g.a, g.b, g.radius)) + ") (end " + p(g.b) + ")" + line + " (fill (type none)))\n";
            case SymbolGraphic::Kind::Polygon: {
                std::string made = "        (polyline (pts";
                for (Point q : g.points) made += " (xy " + p(q) + ")";
                if (!g.points.empty()) made += " (xy " + p(g.points.front()) + ")";
                return made + ")" + line + open;
            }
            case SymbolGraphic::Kind::Text: return "        (text " + quoted(g.text) + " (at " + p(g.a) + " 0)" + effects(toMm(g.radius) * 0.75) + ")\n";
        }
        return {};
    }

    // Hidden supply pins that lie on the net of their name by themselves, as in KiCad.
    bool tied(const Schematic& sheet, const SchSymbol& part, const SymbolPin& pin) const {
        const Point there = pinPosition(part, pin);
        return std::any_of(sheet.symbols.begin(), sheet.symbols.end(), [&](const SchSymbol& s) { return s.symbol.power && !s.symbol.localPower && s.value == pin.name && s.position == there && s.symbol.name == kImplicit; });
    }

    static std::vector<std::string> numbersOf(const SchSymbol& part, const SymbolPin& pin) {
        std::vector<std::string> numbers = part.fields.count(kPinMapField) ? padsOfPin(part, pin.number) : expandPinNumber(pin.number);
        if (numbers.empty()) numbers.push_back(pin.number);
        return numbers;
    }

    std::string pins(const Schematic& sheet, const SchSymbol& part) const {
        std::string made;
        const bool power = part.symbol.power && !part.symbol.localPower;
        for (const SymbolPin& pin : part.symbol.pins) {
            PinType type = pin.type;
            if (power) type = PinType::PowerIn;
            else if (part.symbol.power) type = PinType::Passive;
            // A hidden supply pin is on the net of its name in KiCad; one that is not so here must not become so.
            else if (type == PinType::PowerIn && pin.hidden && !tied(sheet, part, pin)) type = PinType::Passive;
            bool first = true;
            for (const std::string& number : numbersOf(part, pin)) {
                // One pin here for several pads: the others lie hidden under the first.
                made += std::string("        (pin ") + pinTypeName(first ? type : PinType::Passive) + " line (at " + mm(pin.at.x) + " " + mm(pin.at.y) + " " + std::to_string(((pin.angle % 360) + 360) % 360) + ") (length " + mm(pin.length) + ")";
                if (pin.hidden || !first) made += flag("hide", m_out.version >= 9);
                made += " (name " + quoted(power ? part.value : pin.name.empty() ? "~" : pin.name) + effects(1.27) + ") (number " + quoted(number) + effects(1.27) + "))\n";
                first = false;
            }
        }
        return made;
    }

    // The name of the symbol the part is drawn with, which goes into the library of this file.
    std::string intoLibrary(const Schematic& sheet, const SchSymbol& part, Library& library) const {
        const SymbolDef& symbol = part.symbol;
        const bool power = symbol.power && !symbol.localPower;
        const std::string name = itemName(power ? part.value : symbol.name);
        const bool nine = m_out.version >= 9;
        std::ostringstream head;
        if (power || (!symbol.power && part.reference.rfind("#FLG", 0) == 0)) head << " (power)";
        if (symbol.hidePinNumbers || power) head << (nine ? " (pin_numbers (hide yes))" : " (pin_numbers hide)");
        head << " (pin_names (offset " << mm(symbol.pinNameOffset) << ")" << (symbol.hidePinNames || power ? (nine ? " (hide yes)" : " hide") : "") << ")";
        head << " (in_bom yes) (on_board yes)\n";
        int count = 0;
        const auto property = [&](const std::string& key, const std::string& text, bool hidden) {
            head << "      (property " << quoted(key) << " " << quoted(text) << (m_out.version < 7 ? " (id " + std::to_string(count) + ")" : "") << " (at 0 " << number(count * -2.54) << " 0)" << effects(1.27, {}, hidden) << ")\n", ++count;
        };
        property("Reference", symbol.prefix.empty() ? "U" : symbol.prefix, power || symbol.power);
        property("Value", power ? part.value : symbol.value.empty() ? symbol.name : symbol.value, false);
        property("Footprint", symbol.footprint.empty() ? "" : "ctrlEDA:" + itemName(symbol.footprint), true);
        const auto sheetOf = symbol.fields.find("datasheet");
        property("Datasheet", sheetOf == symbol.fields.end() ? "" : sheetOf->second, true);
        for (const auto& [key, text] : symbol.fields) if (key != "datasheet" && key != kPinMapField && !text.empty()) property(m_out.version < 8 && key == "description" ? "ki_description" : fieldName(key), text, true);

        std::string body = pins(sheet, part), drawing;
        for (const SymbolGraphic& g : symbol.graphics) drawing += symbolGraphic(g);
        body = drawing + body;
        const int unit = symbol.units > 1 ? std::max(1, part.unit) : 1;
        std::vector<Library::Variant>& known = library.byName[name];
        for (Library::Variant& variant : known) {
            const auto same = variant.units.find(unit);
            if (variant.head != head.str() || (same != variant.units.end() && same->second != body)) continue;
            variant.units[unit] = body;
            return variant.name;
        }
        known.push_back({known.empty() ? name : name + "_" + std::to_string(known.size() + 1), head.str(), {{unit, body}}});
        return known.back().name;
    }

    // ---- a part on the sheet ----
    std::string part(const Schematic& sheet, const SchSymbol& symbol, std::size_t index, Library& library) {
        const std::string name = intoLibrary(sheet, symbol, library), own = "part" + std::to_string(index);
        const int unit = symbol.symbol.units > 1 ? std::max(1, symbol.unit) : 1, v = m_out.version;
        const int angle = ((symbol.mirror ? 360 - symbol.rotation : symbol.rotation) % 360 + 360) % 360;
        const bool notPlaced = symbol.doNotPlace || m_notPlaced.count(symbol.reference), mark = symbol.symbol.power || (!symbol.reference.empty() && symbol.reference[0] == '#');
        std::ostringstream made;
        made << "  (symbol (lib_id " << quoted("ctrlEDA:" + name) << ") (at " << xy(symbol.position) << " " << angle << ")" << (symbol.mirror ? " (mirror y)" : "") << " (unit " << unit << ")";
        if (v >= 8) made << " (exclude_from_sim no)";
        made << " (in_bom " << (notPlaced && v < 7 ? "no" : "yes") << ") (on_board yes)";
        if (v >= 7) made << " (dnp " << (notPlaced ? "yes" : "no") << ")";
        if (notPlaced && v < 7) m_out.note("Parts that are not fitted: KiCad 6 only leaves them out of the parts list.");
        made << id(own) << "\n";
        int count = 0;
        const auto property = [&](const std::string& key, const std::string& text, const std::string& place, const std::string& look) {
            made << "    (property " << quoted(key) << " " << quoted(text) << (v < 7 ? " (id " + std::to_string(count) + ")" : "") << " (at " << place << ")" << look << ")\n", ++count;
        };
        const SymbolTexts places = symbolTexts(symbol);
        const auto shown = [&](const std::string& key, const std::string& text, const std::string& written, Point start, double usual, bool upright, Coord size, bool hidden) {
            const double font = size > 0 ? static_cast<double>(size) : usual * 1e6;
            const double tall = 0.75 * font / 2, back = places.centred ? 0 : emText(written, strokeFace()).width * font / 2;
            const Point middle = upright ? Point{start.x - static_cast<Coord>(tall), start.y + static_cast<Coord>(back)} : Point{start.x + static_cast<Coord>(back), start.y + static_cast<Coord>(tall)};
            property(key, text, xy(middle) + (upright != (symbol.rotation % 180 != 0) ? " 90" : " 0"), effects(size > 0 ? toMm(size) * 0.75 : 1.27, {}, hidden));
        };
        shown("Reference", symbol.reference, referenceText(symbol), places.hasReference ? places.reference : symbol.position, 1.8, symbol.referenceUpright, symbol.referenceSize, symbol.hideReference || !places.hasReference);
        shown("Value", symbol.value, symbol.value, places.value, 1.5, symbol.valueUpright, symbol.valueSize, symbol.hideValue);
        const std::string middle = xy(symbol.position) + " 0", unseen = effects(1.27, {}, true);
        property("Footprint", symbol.footprint.empty() || mark ? "" : "ctrlEDA:" + itemName(symbol.footprint), middle, unseen);
        const auto data = symbol.fields.find("datasheet");
        property("Datasheet", data == symbol.fields.end() ? "" : data->second, middle, unseen);
        for (const auto& [key, text] : symbol.fields) if (key != "datasheet" && key != kPinMapField && !text.empty()) property(fieldName(key), text, middle, unseen);
        int pinCount = 0;
        for (const SymbolPin& pin : symbol.symbol.pins) for (const std::string& number : numbersOf(symbol, pin)) made << "    (pin " << quoted(number) << id(own + ".pin" + std::to_string(pinCount++)) << ")\n";

        // What the part is called on each of the sheets this file is drawn as.
        if (v >= 7) made << "    (instances (project " << quoted(m_out.project);
        const std::string ownId = uuid(m_sheets[m_file].file + "." + own);
        for (const Use& use : m_sheets[m_file].uses) {
            const SchSymbol* there = index < use.sheet->symbols.size() ? &use.sheet->symbols[index] : nullptr;
            if (symbol.id > 0) for (const SchSymbol& other : use.sheet->symbols) if (other.id == symbol.id) there = &other;
            const std::string reference = there ? there->reference : symbol.reference;
            const std::string below = use.path.substr(1 + m_top.size());   // without the top sheet
            if (v >= 7) made << " (path " << quoted(use.path) << " (reference " << quoted(reference) << ") (unit " << unit << "))";
            else m_instances << "    (path " << quoted(below + "/" + ownId) << " (reference " << quoted(reference) << ") (unit " << unit << ") (value " << quoted(symbol.value) << ") (footprint " << quoted(symbol.footprint.empty() || mark ? "" : "ctrlEDA:" + itemName(symbol.footprint)) << "))\n";
            if (!mark && (unit == 1 || !m_parts.count(reference))) {
                const std::string named = use.name.size() > 1 ? use.name.substr(1, use.name.size() - 2) : "Root";
                m_parts[reference] = {below + "/" + ownId, v >= 9 ? use.name : named, m_sheets[m_file].file};
            }
        }
        if (v >= 7) made << "))";
        made << "\n  )\n";
        return made.str();
    }

    // ---- wires, buses and where they meet ----
    std::string wires(const Schematic& sheet) {
        std::ostringstream made;
        const std::vector<SchWire>& all = sheet.wires;
        const auto line = [&](const char* kind, const SchWire& wire, const std::string& what) {
            made << "  (" << kind << " (pts (xy " << xy(wire.a) << ") (xy " << xy(wire.b) << "))" << stroke(wire.line.width, wire.line.stroke, wire.line.colour) << id(what) << ")\n";
        };
        const auto onBus = [&](Point p) { return std::any_of(all.begin(), all.end(), [&](const SchWire& w) { return w.bus && onLine(w.a, w.b, p); }); };
        std::vector<SchWire> drawn;   // as they are written, for the dots where they meet
        for (std::size_t i = 0; i < all.size(); ++i) {
            SchWire wire = all[i];
            const std::string what = "wire" + std::to_string(i);
            if (wire.bus) {
                line("bus", wire, what);
                drawn.push_back(wire);
                continue;
            }
            // A wire meets a bus in an entry there.
            int entries = 0;
            bool gone = false;
            const auto entry = [&](Point from, Point to) {
                made << "  (bus_entry (at " << xy(from) << ") (size " << mm(to.x - from.x) << " " << mm(from.y - to.y) << ")" << stroke(0, SymbolGraphic::Stroke::Default, {}, SymbolGraphic::Stroke::Default) << id(what + ".entry" + std::to_string(entries++)) << ")\n";
            };
            for (int end = 0; end < 2 && !gone; ++end) {
                const Point there = end ? wire.b : wire.a, other = end ? wire.a : wire.b;
                if (!onBus(there)) continue;
                const double length = std::hypot(static_cast<double>(other.x - there.x), static_cast<double>(other.y - there.y));
                const bool straight = there.x == other.x || there.y == other.y;
                // Up to the first name or pin on it.
                double most = 2'540'000;
                const auto see = [&](Point p) { if (!(p == there) && onLine(wire.a, wire.b, p)) most = std::min(most, std::hypot(static_cast<double>(p.x - there.x), static_cast<double>(p.y - there.y))); };
                for (const SchLabel& label : sheet.labels) see(label.at);
                for (const SchWire& more : all) if (!(more == all[i])) see(more.a), see(more.b);
                if (!straight || length <= most + 1) {
                    entry(there, other);
                    gone = true;
                    break;
                }
                const Point cut{there.x + (other.x > there.x ? 1 : other.x < there.x ? -1 : 0) * static_cast<Coord>(most), there.y + (other.y > there.y ? 1 : other.y < there.y ? -1 : 0) * static_cast<Coord>(most)};
                entry(there, cut);
                (end ? wire.b : wire.a) = cut;
            }
            if (gone) continue;
            line("wire", wire, what);
            drawn.push_back(wire);
        }
        // Lines that cross are joined in KiCad only by a dot; here by an end, a pin or a name at that place.
        std::vector<Point> pins;
        for (const SchSymbol& symbol : sheet.symbols) {
            // A wire that runs through a pin that must stay open does not join it.
            for (const SymbolPin& pin : symbol.symbol.pins) if (pin.type != PinType::NoConnect) pins.push_back(pinPosition(symbol, pin));
            if (!symbol.symbol.jumpers.empty() || symbol.symbol.sameNumbersJoined) m_out.note("Pins a part joins inside itself need KiCad 10: here they are pins apart.");
        }
        for (const SchSheetBox& box : sheet.boxes) for (const SheetPin& pin : box.pins) pins.push_back(pin.at);
        std::set<std::pair<Coord, Coord>> places;
        for (const SchWire& wire : drawn) places.insert({wire.a.x, wire.a.y}), places.insert({wire.b.x, wire.b.y});
        for (Point p : pins) places.insert({p.x, p.y});
        for (const SchLabel& label : sheet.labels) places.insert({label.at.x, label.at.y});
        int dots = 0;
        for (const auto& [x, y] : places) {
            const Point p{x, y};
            for (const bool bus : {false, true}) {
                int through = 0, ends = 0;
                for (const SchWire& wire : drawn) {
                    if (wire.bus != bus) continue;
                    if (wire.a == p || wire.b == p) ++ends;
                    else if (inside(wire, p)) ++through;
                }
                if (through + ends == 0) continue;
                const int onIt = static_cast<int>(std::count(pins.begin(), pins.end(), p));
                if ((through && (through > 1 || ends || onIt)) || ends + onIt > 2) made << "  (junction (at " << xy(p) << ") (diameter 0) (color 0 0 0 0)" << id("dot" + std::to_string(dots++)) << ")\n";
            }
        }
        return made.str();
    }

    std::string shapeName(LabelShape shape) const { return shape == LabelShape::TriState ? "tri_state" : labelShapeName(shape); }

    std::string label(const Schematic& sheet, const SchLabel& one, const std::string& what, bool goesOut) {
        const int way = labelDirection(sheet, one);
        const bool local = !one.global && !one.hierarchical && !goesOut, back = way == 180 || way == 270;
        std::ostringstream made;
        made << "  (" << (one.global ? "global_label" : local ? "label" : "hierarchical_label") << " " << quoted(netText(plainName(one.net)));
        if (!local) made << " (shape " << shapeName(one.shape) << ")";
        made << " (at " << xy(one.at) << " " << way << ")" << effects(1.27, std::string(back ? "right" : "left") + (local ? " bottom" : "")) << id(what) << ")\n";
        return made.str();
    }

    std::string text(const std::string& words, Point place, int rotation, double size, const std::string& justify, bool bold, bool italic, const std::string& what) const {
        return "  (text " + quoted(words) + (m_out.version >= 8 ? " (exclude_from_sim no)" : "") + " (at " + xy(place) + " " + std::to_string(rotation) + ")" + effects(size, justify, false, bold, italic) + id(what) + ")\n";
    }

    std::string flagOf(Point place, const std::string& netClass, const std::string& partClass, const std::string& what) {
        if (m_out.version < 7) {
            m_out.note("Net classes written on the sheet need KiCad 7; the board of KiCad 6 has the nets of each class by name.");
            return {};
        }
        std::ostringstream made;
        made << "  (netclass_flag \"\" (length 2.54) (shape round) (at " << xy(place) << " 0)" << effects(1.27, "left bottom") << id(what) << "\n";
        const auto each = [&](const char* key, const std::string& names) {
            std::istringstream list(names);
            for (std::string one; std::getline(list, one, ',');) {
                one.erase(0, one.find_first_not_of(' '));
                while (!one.empty() && one.back() == ' ') one.pop_back();
                if (!one.empty()) made << "    (property \"" << key << "\" " << quoted(one) << " (at " << xy({place.x + 635'000, place.y + 2'540'000}) << " 0)" << effects(1.27, "left", false, false, true) << ")\n";
            }
        };
        each("Netclass", netClass);
        if (m_out.version >= 9) each(kPartClassField, partClass);
        made << "  )\n";
        return made.str();
    }

    std::string drawing(const SymbolGraphic& g, const std::string& what) {
        const std::string look = stroke(g.width, g.stroke, g.colour, SymbolGraphic::Stroke::Dashed);
        const std::string fill = std::string(" (fill (type ") + (g.filled ? "outline" : "none") + "))";
        const auto line = [&](const std::vector<Point>& points, bool closed) {
            std::string made = "(polyline (pts";
            for (Point p : points) made += " (xy " + xy(p) + ")";
            if (closed) made += " (xy " + xy(points.front()) + ")";
            return made + ")" + look + (m_out.version >= 7 ? fill : std::string()) + id(what) + ")";
        };
        if (g.area) {
            const std::vector<Point> ring = areaCorners(g);
            if (ring.size() < 3) return {};
            std::string made;
            if (m_out.version >= 9) made = "  (rule_area " + line(ring, true) + ")\n";
            else made = "  " + line(ring, true) + "\n", m_out.note("Rule areas on a sheet need KiCad 9: here they are only drawn.");
            if (m_out.version >= 9 && !(g.netClass.empty() && g.partClass.empty())) made += flagOf(ring.front(), g.netClass, g.partClass, what + ".flag");
            return made;
        }
        const bool shapes = m_out.version >= 7;
        switch (g.kind) {
            case SymbolGraphic::Kind::Line: return "  " + line({g.a, g.b}, false) + "\n";
            case SymbolGraphic::Kind::Polygon: return g.points.size() < 3 ? std::string() : "  " + line(g.points, true) + "\n";
            case SymbolGraphic::Kind::Rect:
                if (!shapes) return "  " + line({g.a, {g.b.x, g.a.y}, g.b, {g.a.x, g.b.y}}, true) + "\n";
                return "  (rectangle (start " + xy(g.a) + ") (end " + xy(g.b) + ")" + look + fill + id(what) + ")\n";
            case SymbolGraphic::Kind::Circle: {
                if (shapes) return "  (circle (center " + xy(g.a) + ") (radius " + mm(g.radius) + ")" + look + fill + id(what) + ")\n";
                std::vector<Point> round = arcPoints({g.a.x - g.radius, g.a.y}, {g.a.x + g.radius, g.a.y}, g.radius), rest = arcPoints({g.a.x + g.radius, g.a.y}, {g.a.x - g.radius, g.a.y}, g.radius);
                round.pop_back(), rest.pop_back();
                round.insert(round.end(), rest.begin(), rest.end());
                return "  " + line(round, true) + "\n";
            }
            case SymbolGraphic::Kind::Arc:
                if (shapes) return "  (arc (start " + xy(g.a) + ") (mid " + xy(arcMiddle(g.a, g.b, g.radius)) + ") (end " + xy(g.b) + ")" + look + fill + id(what) + ")\n";
                return "  " + line(arcPoints(g.a, g.b, g.radius), false) + "\n";
            case SymbolGraphic::Kind::Text: return text(g.text, g.a, 0, toMm(g.radius) * 0.75, {}, false, false, what);
        }
        return {};
    }

    std::string picture(const SchImage& image, const std::string& what) {
        int across = 0, down = 0;
        double dpi = 0;
        if (!imagePixels(image.data, across, down, dpi) || across <= 0) {
            m_out.note("A picture that is no PNG or JPEG is left out.");
            return {};
        }
        // Up to KiCad 7 every picture counts as one of 300 dots per inch.
        if (dpi <= 1 || m_out.version < 8) dpi = 300;
        if (image.rotation % 360 != 0) m_out.note("Turned pictures stand upright.");
        const double wide = toMm(image.rotation % 180 == 0 ? image.width : image.height);
        const std::string data = toBase64(image.data);
        std::string made = "  (image (at " + xy({image.at.x + image.width / 2, image.at.y + image.height / 2}) + ") (scale " + number(wide / (across * 25.4 / dpi)) + ")" + id(what) + "\n    (data";
        for (std::size_t i = 0; i < data.size(); i += 76) made += m_out.version >= 8 ? "\n      \"" + data.substr(i, 76) + "\"" : "\n      " + data.substr(i, 76);
        return made + "\n    )\n  )\n";
    }

    std::string table(const SchTable& one, const std::string& what) {
        if (one.rotation % 360 != 0) m_out.note("Turned tables stand upright.");
        const bool real = m_out.version >= 9;
        if (!real) m_out.note("Tables need KiCad 9: here they are lines and texts.");
        const double size = toMm(one.textSize), margin = size * 0.75;
        std::ostringstream made;
        const std::string border = " (stroke (width 0) (type solid))";
        if (real) {
            made << "  (table (column_count " << one.columns.size() << ") (border (external yes) (header " << (one.header ? "yes" : "no") << ")" << border << ") (separators (rows yes) (cols yes)" << border << ") (column_widths";
            for (Coord width : one.columns) made << " " << mm(width);
            made << ") (row_heights";
            for (Coord height : one.rows) made << " " << mm(height);
            made << ")\n    (cells\n";
        }
        Coord y = one.at.y;
        for (std::size_t r = 0; r < one.rows.size(); y -= one.rows[r], ++r) {
            Coord x = one.at.x;
            for (std::size_t c = 0; c < one.columns.size(); x += one.columns[c], ++c) {
                const int row = static_cast<int>(r), column = static_cast<int>(c);
                const std::string cell = r < one.cells.size() && c < one.cells[r].size() ? one.cells[r][c] : std::string(), own = what + "." + std::to_string(r) + "." + std::to_string(c);
                const char way = one.alignOf(row, column);
                const SchTable::Merge* joined = one.mergeAt(row, column);
                const bool hidden = one.hidden(row, column);
                Coord wide = one.columns[c], high = one.rows[r];
                if (joined && !hidden) {
                    wide = high = 0;
                    for (int k = 0; k < joined->columns; ++k) wide += one.columns[c + static_cast<std::size_t>(k)];
                    for (int k = 0; k < joined->rows; ++k) high += one.rows[r + static_cast<std::size_t>(k)];
                }
                const std::string justify = way == 'l' ? "left" : way == 'r' ? "right" : "";
                const bool bold = one.header && r == 0;
                if (real) {
                    made << "      (table_cell " << quoted(cell) << " (exclude_from_sim no) (at " << xy({x, y}) << " 0) (size " << mm(wide) << " " << mm(high) << ") (margins " << number(margin) << " " << number(margin) << " " << number(margin) << " " << number(margin) << ") (span "
                         << (hidden ? 0 : joined ? joined->columns : 1) << " " << (hidden ? 0 : joined ? joined->rows : 1) << ") (fill (type none))" << effects(size, justify, false, bold) << id(own) << ")\n";
                } else if (!hidden) {
                    SymbolGraphic frame{SymbolGraphic::Kind::Rect, {x, y}, {x + wide, y - high}, 0, false};
                    frame.stroke = SymbolGraphic::Stroke::Solid;
                    made << drawing(frame, own);
                    const Coord in = fromMm(margin);
                    if (!cell.empty()) made << text(cell, {way == 'l' ? x + in : way == 'r' ? x + wide - in : x + wide / 2, y - high / 2}, 0, size, justify, bold, false, own + ".text");
                }
            }
        }
        if (real) made << "    )\n  )\n";
        return made.str();
    }

    std::string box(const SchSheetBox& one) {
        const std::string file = m_sheets[m_fileOf.at({m_file, one.copyOf.empty() ? one.name : one.copyOf})].file, own = "box." + one.name;
        const Point corner{one.position.x, one.position.y + one.height};
        const int v = m_out.version;
        std::ostringstream made;
        made << "  (sheet (at " << xy(corner) << ") (size " << mm(one.width) << " " << mm(one.height) << ")" << (v < 8 ? " (fields_autoplaced)" : " (fields_autoplaced yes)") << " (stroke (width 0.1524) (type solid)) (fill (color 0 0 0 0.0000))" << id(own) << "\n"
             << "    (property \"" << (v >= 7 ? "Sheetname" : "Sheet name") << "\" " << quoted(one.name) << (v < 7 ? " (id 0)" : "") << " (at " << xy({corner.x, corner.y + 711'200}) << " 0)" << effects(1.27, "left bottom") << ")\n"
             << "    (property \"" << (v >= 7 ? "Sheetfile" : "Sheet file") << "\" " << quoted(file) << (v < 7 ? " (id 1)" : "") << " (at " << xy({corner.x, one.position.y - 584'200}) << " 0)" << effects(1.27, "left top") << ")\n";
        for (std::size_t i = 0; i < one.pins.size(); ++i) {
            const SheetPin& pin = one.pins[i];
            const int angle = (sheetPinDirection(one, pin) + 180) % 360;
            made << "    (pin " << quoted(netText(pin.name)) << " " << shapeName(pin.shape) << " (at " << xy(pin.at) << " " << angle << ")" << effects(1.27, angle == 180 || angle == 270 ? "left" : "right") << id(own + ".pin" + std::to_string(i)) << ")\n";
        }
        const std::string ownId = boxId(m_file, one);
        if (v >= 7) made << "    (instances (project " << quoted(m_out.project);
        for (const Use& use : m_sheets[m_file].uses) {
            int page = 0;
            for (const SheetFile& below : m_sheets) for (const Use& other : below.uses) if (other.path == use.path + "/" + ownId) page = other.page;
            if (v >= 7) made << " (path " << quoted(use.path) << " (page \"" << page << "\"))";
            else m_pagesOld << "    (path " << quoted(use.path.substr(1 + m_top.size()) + "/" + ownId) << " (page \"" << page << "\"))\n";
        }
        if (v >= 7) made << "))\n";
        made << "  )\n";
        return made.str();
    }

    std::string titleBlock(const SheetInfo& sheet) const {
        std::array<std::string, 9> comments = sheet.comments;
        // KiCad has no place of their own for these.
        for (const auto& [what, text] : {std::pair{"Number", sheet.number}, {"Author", sheet.author}}) {
            if (text.empty()) continue;
            const std::string words = std::string(what) + ": " + text;
            if (std::find(comments.begin(), comments.end(), words) != comments.end()) continue;
            if (const auto free = std::find(comments.begin(), comments.end(), std::string()); free != comments.end()) *free = words;
        }
        std::string made;
        const auto line = [&](const char* key, const std::string& text) { if (!text.empty()) made += std::string(" (") + key + " " + quoted(text) + ")"; };
        line("title", sheet.title), line("date", sheet.date), line("rev", sheet.revision), line("company", sheet.company);
        for (std::size_t i = 0; i < comments.size(); ++i) if (!comments[i].empty()) made += " (comment " + std::to_string(i + 1) + " " + quoted(comments[i]) + ")";
        return made.empty() ? made : "  (title_block" + made + ")\n";
    }

    std::string sheet(std::size_t file) {
        m_file = file;
        const Schematic& one = *m_sheets[file].uses.front().sheet;
        const int v = m_out.version;
        const auto [wide, high] = sheetSize(one.sheet);
        const double height = high > 0 ? high : 210;
        // The upper left corner of the paper is the origin there. What lies on the grid stays on it.
        const auto onGrid = [](Coord value) { return static_cast<Coord>(std::llround(static_cast<double>(value) / 1'270'000.0)) * 1'270'000; };
        m_x = -onGrid(one.sheet.origin.x), m_y = onGrid(one.sheet.origin.y + fromMm(height));
        static const std::map<std::string, std::string> papers = {{"Letter", "USLetter"}, {"Legal", "USLegal"}, {"Tabloid", "USLedger"}};
        const auto named = papers.find(one.sheet.paper);
        std::ostringstream made;
        made << "(kicad_sch (version " << (v >= 9 ? "20250114" : v == 8 ? "20231120" : v == 7 ? "20230121" : "20211123") << ") " << (v >= 8 ? "(generator \"eeschema\") (generator_version \"" + std::to_string(v) + ".0\")" : "(generator eeschema)") << "\n";
        const std::string own = file == 0 ? m_top : uuid(m_sheets[file].file);
        made << (v >= 8 ? "  (uuid \"" + own + "\")\n" : "  (uuid " + own + ")\n") << "  (paper ";
        if (one.sheet.paper == "User") made << "\"User\" " << number(wide) << " " << number(high) << ")\n";
        else if (wide <= 0) made << "\"A4\")\n";
        else made << quoted(named == papers.end() ? one.sheet.paper : named->second) << (one.sheet.landscape ? "" : " portrait") << ")\n";
        made << titleBlock(one.sheet);

        Library library;
        std::string parts;
        std::ostringstream rest;
        for (std::size_t i = 0; i < one.symbols.size(); ++i) {
            const SchSymbol& symbol = one.symbols[i];
            if (symbol.symbol.name == kImplicit && symbol.symbol.power) {
                // The pin does it by itself.
                const bool there = std::any_of(one.symbols.begin(), one.symbols.end(), [&](const SchSymbol& s) {
                    return !s.symbol.power && std::any_of(s.symbol.pins.begin(), s.symbol.pins.end(), [&](const SymbolPin& pin) { return pin.hidden && pin.type == PinType::PowerIn && pin.name == symbol.value && pinPosition(s, pin) == symbol.position; });
                });
                if (!there) rest << label(one, {symbol.value, symbol.position, true}, "tie" + std::to_string(i), false);
                continue;
            }
            parts += part(one, symbol, i, library);
            // A supply known on its own sheet only is a drawing with a plain name on it.
            if (symbol.symbol.power && symbol.symbol.localPower) {
                m_out.note("Power symbols of one sheet need KiCad 10: here they are a drawing with a net name on it.");
                for (const SymbolPin& pin : symbol.symbol.pins) rest << label(one, {symbol.value, pinPosition(symbol, pin)}, "local" + std::to_string(i), false);
            }
        }
        made << "  (lib_symbols\n";
        for (const auto& [name, variants] : library.byName) {
            for (const Library::Variant& variant : variants) {
                made << "    (symbol " << quoted("ctrlEDA:" + variant.name) << variant.head;
                for (const auto& [unit, body] : variant.units) made << "      (symbol " << quoted(variant.name + "_" + std::to_string(unit) + "_1") << "\n" << body << "      )\n";
                made << "    )\n";
            }
        }
        made << "  )\n";
        for (const auto& [name, members] : one.busAliases) {
            made << "  (bus_alias " << quoted(name) << " (members";
            std::istringstream list(members);
            for (std::string member; list >> member;) made << " " << quoted(netText(member));
            made << "))\n";
        }
        made << wires(one);
        for (std::size_t i = 0; i < one.noConnects.size(); ++i) made << "  (no_connect (at " << xy(one.noConnects[i]) << ")" << id("open" + std::to_string(i)) << ")\n";
        for (std::size_t i = 0; i < one.drawings.size(); ++i) made << drawing(one.drawings[i], "drawing" + std::to_string(i));
        for (std::size_t i = 0; i < one.images.size(); ++i) made << picture(one.images[i], "image" + std::to_string(i));
        for (std::size_t i = 0; i < one.tables.size(); ++i) made << table(one.tables[i], "table" + std::to_string(i));
        for (std::size_t i = 0; i < one.texts.size(); ++i) {
            const SchText& note = one.texts[i];
            const std::string what = "text" + std::to_string(i);
            if (note.directive) {
                made << flagOf(note.at, note.text, {}, what);
                continue;
            }
            // Its lowest line is the place there, the first one here.
            const Coord under = static_cast<Coord>(kLineSpacing * static_cast<double>(linesOf(note.text).size() - 1) * static_cast<double>(note.size));
            const Point place = note.rotation == 90 ? Point{note.at.x + under, note.at.y} : Point{note.at.x, note.at.y - under};
            made << text(note.text, place, note.rotation, toMm(note.size) * 0.75, "left bottom", note.bold, note.italic, what);
        }
        // A plain name spelled as a pin of the box goes out of the sheet here; in KiCad only a hierarchical one does.
        std::set<std::string> ways;
        for (const Use& use : m_sheets[file].uses) if (const auto pins = m_pinsOf.find(use.path); pins != m_pinsOf.end()) ways.insert(pins->second.begin(), pins->second.end());
        // A plain name of the top sheet spelled as a supply is that supply here, as is one of a bus with a global name.
        std::set<std::string> known;
        if (file == 0) known = m_everywhere;
        for (const SchLabel& bus : one.labels) if (bus.global) for (const std::string& member : busMembers(bus.net)) known.insert(member);
        for (std::size_t i = 0; i < one.labels.size(); ++i) {
            SchLabel written = one.labels[i];
            const bool goesOut = !written.global && ways.count(written.net);
            if (!goesOut && !written.hierarchical && known.count(written.net)) written.global = true;
            made << label(one, written, "label" + std::to_string(i), goesOut);
        }
        made << rest.str() << parts;
        for (std::size_t i = 0; i < one.boxes.size(); ++i) {
            for (const Use& use : m_sheets[file].uses) for (const SheetPin& pin : one.boxes[i].pins) m_pinsOf[use.path + "/" + boxId(file, one.boxes[i])].insert(pin.name);
            made << box(one.boxes[i]);
        }
        if (file == 0) {
            made << "  (sheet_instances (path \"/\" (page \"1\"))";
            if (v < 7) {
                // KiCad 6 keeps all of them in the top sheet: written when the other sheets are.
                made << "\n@pages  )\n  (symbol_instances\n@parts  )\n)\n";
                return made.str();
            }
            made << ")\n";
        }
        made << ")\n";
        return made.str();
    }

public:
    void finish() {
        if (m_out.version >= 7) return;
        std::string& top = m_files[m_out.project + ".kicad_sch"];
        for (const auto& [mark, text] : {std::pair{std::string("\n@pages"), "\n" + m_pagesOld.str()}, {std::string("\n@parts"), "\n" + m_instances.str()}}) top.replace(top.rfind(mark), mark.size(), text);
    }

private:
    const Board& m_board;
    const Schematic& m_root;
    Out& m_out;
    std::map<std::string, std::string>& m_files;
    std::map<std::string, Placed>& m_parts;
    std::set<std::string> m_notPlaced, m_everywhere;
    std::vector<SheetFile> m_sheets;
    std::map<std::pair<std::size_t, std::string>, std::size_t> m_fileOf;   // a file and the name of a box in it -> the file of that sheet
    std::map<std::string, std::size_t> m_shared;   // a drawing used on different sheets -> its file
    std::map<std::string, std::set<std::string>> m_pinsOf;                 // the pins of the box, by the path of the sheet
    std::set<std::string> m_taken;
    std::string m_top;
    int m_pages = 0;
    std::size_t m_file = 0;
    Coord m_x = 0, m_y = 0;
    std::ostringstream m_instances, m_pagesOld;   // for KiCad 6
};

}  // namespace

std::set<std::string> namesEverywhere(const Schematic& schematic) {
    std::set<std::string> names;
    const std::function<void(const Schematic&)> collect = [&](const Schematic& sheet) {
        for (const SchLabel& label : sheet.labels) if (label.global) names.insert(label.net);
        for (const SchSymbol& symbol : sheet.symbols) if (symbol.symbol.power && !symbol.symbol.localPower) names.insert(symbol.value);
        for (const Schematic& child : sheet.children) collect(child);
    };
    collect(schematic);
    return names;
}

std::string netName(const Board& board, const std::string& name, const std::set<std::string>& everywhere) {
    // A board that came from KiCad has the names already.
    if (name.empty() || name[0] == '/' || board.schematic.empty()) return name;
    if (everywhere.count(name)) return netText(name);
    if (name.rfind(kTopSheetNet, 0) == 0) return "/" + netText(plainName(name));
    if (name.rfind("Net-(", 0) == 0) {
        const std::size_t dash = name.rfind('-');
        return name.find("-Pad") == std::string::npos && dash > 5 && name.back() == ')' ? name.substr(0, dash) + "-Pad" + name.substr(dash + 1) : name;
    }
    if (name.rfind("unconnected-(", 0) == 0) return name;
    // The sheets it is in, then its own name.
    std::string path = "/", left = name;
    const Schematic* sheet = &board.schematic;
    for (bool found = true; found && sheet;) {
        found = false;
        for (std::size_t i = 0; i < sheet->boxes.size() && i < sheet->children.size(); ++i) {
            const std::string& box = sheet->boxes[i].name;
            if (left.size() <= box.size() + 1 || left.compare(0, box.size(), box) != 0 || left[box.size()] != '/') continue;
            path += netText(box) + "/", left = left.substr(box.size() + 1), sheet = &sheet->children[i], found = true;
            break;
        }
    }
    return path + netText(left);
}

void writeSchematic(const Board& board, Out& out, std::map<std::string, std::string>& files, std::map<std::string, Placed>& parts) {
    SchematicWriter writer(board, out, files, parts);
    writer.write();
    writer.finish();
}

}  // namespace ctrleda::io::kicad
