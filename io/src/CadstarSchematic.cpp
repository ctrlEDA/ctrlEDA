// Schematics of CADSTAR from their archive.
#include "ctrleda/io/Cadstar.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <set>

#include "CadstarFile.h"
#include "TextSheet.h"
#include "ctrleda/io/BoardFile.h"

namespace ctrleda::io {

using namespace core;
using namespace cadstar;

namespace {

class Maker {
public:
    Maker(const Node& top, KicadProjectReport* report) : m_top(top), m_report(report) {}

    Schematic make() {
        m_drawing = m_top.child("SCHEMATIC");
        if (!m_drawing) throw std::runtime_error("This archive of CADSTAR holds a library, not a schematic");
        m_parts.read(m_top);
        m_library = byName(m_top.child("LIBRARY"), "SYMDEF");
        const Node* assigned = m_top.child("ASSIGNMENTS");
        const Node* codes = assigned ? assigned->child("CODEDEFS") : nullptr;
        m_lines = byName(codes, "LINECODE"), m_texts = byName(codes, "TEXTCODE");
        if (const Node* sheets = m_top.child("SHEETS")) {
            for (const Node& one : sheets->inside) {
                if (one.name != "SHEET" || one.word() == "NO_SHEET") continue;
                m_sheets[one.word()] = m_pages.size();
                m_pages.push_back({});
                m_pages.back().name = one.word(1);
            }
        }
        if (m_pages.empty()) m_pages.resize(1);
        m_symbols = byName(m_drawing, "SYMBOL"), m_blocks = byName(m_drawing, "BLOCK"), m_buses = byName(m_drawing, "BUS");

        names();
        for (const Node& one : m_drawing->inside) {
            if (one.name == "SYMBOL") symbol(one);
            else if (one.name == "FIGURE") figure(one, page(one.word(2)), {});
            else if (one.name == "TEXT") text(one, page(one.word(3)), {});
            else if (one.name == "BUS") bus(one);
            else if (one.name == "BLOCK") block(one);
            else if (one.name == "DOCSYMBOL") {
                const auto drawn = m_library.find(one.word(1));
                if (drawn != m_library.end()) drawing(*drawn->second, page(one.word(2)), placedAs(one, drawn->second->place()));
            }
        }
        contacts();
        for (const Node& one : m_drawing->inside) if (one.name == "NET") net(one);
        nameNets(m_pages, [](const std::string& name) { return !name.empty() && name[0] == '$'; });

        // The name of a signal is one net on all sheets.
        std::map<std::string, std::set<const NamedPage*>> on;
        for (const NamedPage& one : m_pages) {
            for (const SchLabel& label : one.sheet.labels) on[label.net].insert(&one);
            for (const auto& [at, name] : one.known) on[name].insert(&one), on[name].insert(nullptr);
        }
        for (NamedPage& one : m_pages) for (SchLabel& label : one.sheet.labels) label.global = label.global || on[label.net].size() > 1;

        std::vector<std::pair<std::string, Schematic>> all;
        for (NamedPage& one : m_pages) all.push_back({one.name, std::move(one.sheet)});
        Schematic made = pagesTogether(std::move(all));
        finishSchematic(made, m_report);
        compareNets(made, m_listed, [&](const std::string& words) { note(words); });
        return made;
    }

private:
    const Node& m_top;
    KicadProjectReport* m_report;
    const Node* m_drawing = nullptr;
    Parts m_parts;
    std::map<std::string, const Node*> m_library, m_symbols, m_blocks, m_buses, m_lines, m_texts;
    std::map<std::string, std::size_t> m_sheets;
    std::vector<NamedPage> m_pages;
    std::map<std::string, std::string> m_names;                              // net -> its name
    std::map<std::pair<std::string, int>, std::string> m_netAt;              // symbol and terminal -> net
    std::map<std::pair<std::string, int>, std::pair<std::string, std::string>> m_pinAt;   // ... -> reference and number
    std::map<std::pair<std::string, int>, Point> m_tips;                     // ... -> its place on the sheet
    std::map<const NamedPage*, std::map<std::pair<Coord, Coord>, std::set<std::string>>> m_contacts;   // where the nets have an end or a corner
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> m_listed;
    std::set<std::string> m_said;
    int m_ports = 0;

    void note(const std::string& words) {
        if (m_report && m_said.insert(words).second) m_report->notes.push_back(words);
    }
    NamedPage* page(const std::string& id) {
        if (m_sheets.empty()) return &m_pages.front();   // the file names no sheets
        const auto found = m_sheets.find(id);
        return found == m_sheets.end() ? nullptr : &m_pages[found->second];
    }
    void names() {
        std::set<std::string> taken;
        for (const Node& one : m_drawing->inside) {
            if (one.name != "NET") continue;
            std::string name = one.of("SIGNAME");
            if (name.empty()) name = "$" + (one.has("SIGNUM") ? one.of("SIGNUM") : one.word());
            while (!taken.insert(name).second) name += "'";
            m_names[one.word()] = name;
            for (const Node& term : one.inside) if (term.name == "TERM") m_netAt[{term.word(1), static_cast<int>(term.number(2))}] = name;
        }
    }

    // ---- drawings ----

    std::vector<SymbolGraphic> graphicsOf(const Node& from, const std::optional<Placed>& placed) const {
        std::vector<SymbolGraphic> made;
        const Node* shape = shapeIn(from);
        if (!shape) return made;
        const bool open = shape->name == "OPENSHAPE", filled = shape->name == "SOLID";
        const auto put = [&](std::vector<Piece> pieces) {
            if (placed) for (Piece& one : pieces) one = (*placed)(one);
            // A circle is drawn as two halves, or as one arc that comes back.
            if (pieces.size() == 2 && pieces[0].sweep != 0 && pieces[0].sweep == pieces[1].sweep && std::abs(pieces[0].sweep) == 180 && pieces[0].a == pieces[1].b) {
                const double r = std::hypot(static_cast<double>(pieces[0].a.x - pieces[0].centre.x), static_cast<double>(pieces[0].a.y - pieces[0].centre.y));
                made.push_back(circleOf(pieces[0].centre, static_cast<Coord>(std::llround(r)), filled));
                return;
            }
            const std::vector<Point> run = runOf(pieces);
            const bool straight = std::all_of(pieces.begin(), pieces.end(), [](const Piece& one) { return one.sweep == 0; });
            if (straight && run.size() == 5 && run.front() == run.back() && ((run[0].x == run[1].x && run[1].y == run[2].y && run[2].x == run[3].x && run[3].y == run[0].y) || (run[0].y == run[1].y && run[1].x == run[2].x && run[2].y == run[3].y && run[3].x == run[0].x))) {
                made.push_back(boxOf(run[0], run[2], filled));
                return;
            }
            if (filled || (!open && run.size() > 3)) {
                std::vector<Point> ring = run;
                while (ring.size() > 1 && ring.front() == ring.back()) ring.pop_back();
                if (ring.size() >= 3) made.push_back(shapeOf(std::move(ring), filled));
                return;
            }
            for (const Piece& one : pieces) {
                if (one.a == one.b) continue;
                SymbolGraphic line = lineOf(one.a, one.b);
                if (const Coord bow = one.bow(); bow != 0) line.kind = SymbolGraphic::Kind::Arc, line.radius = bow;
                made.push_back(line);
            }
        };
        put(piecesOf(*shape));
        for (const Node& one : shape->inside) if (one.name == "CUTOUT") put(piecesOf(one));
        if (const auto code = m_lines.find(from.word(1)); code != m_lines.end()) {
            const Node* style = code->second->child("STYLE");
            const std::string how = style ? (style->inside.empty() ? style->word() : style->inside.front().name) : std::string();
            if (how == "DOT" || how.rfind("DASH", 0) == 0) for (SymbolGraphic& one : made) one.stroke = how == "DOT" ? SymbolGraphic::Stroke::Dotted : SymbolGraphic::Stroke::Dashed;
        }
        return made;
    }
    Coord heightOf(const std::string& code) const {
        const auto found = m_texts.find(code);
        const Coord high = found == m_texts.end() ? 0 : found->second->length(3) * 19 / 24;
        return high > 0 ? std::clamp<Coord>(high, 300'000, 100'000'000) : 1'500'000;
    }
    void figure(const Node& from, NamedPage* on, const std::optional<Placed>& placed) {
        if (!on) return;
        const auto code = m_lines.find(from.word(1));
        for (SymbolGraphic& one : graphicsOf(from, placed)) {
            if (code != m_lines.end()) one.width = std::clamp<Coord>(code->second->length(2), 0, 5'000'000);
            on->sheet.drawings.push_back(one);
        }
    }
    void words(NamedPage* on, std::string text, Point at, const std::string& code, double turn, std::pair<int, int> align, double scale = 1) {
        while (!text.empty() && text.back() == '\n') text.pop_back();
        if (!on || text.empty()) return;
        on->sheet.texts.push_back(noteOf(text, at, static_cast<Coord>(std::llround(static_cast<double>(heightOf(code)) * scale)), static_cast<int>(std::lround(turn / 90)) * 90, align.first, align.second));
    }
    void text(const Node& from, NamedPage* on, const std::optional<Placed>& placed) {
        const Point at = placed ? (*placed)(from.place()) : from.place();
        std::pair<int, int> align = alignOf(from);
        double turn = from.angle();
        if (placed) turn = placed->turn + (placed->mirror ? 360 - turn : turn), align.first = placed->mirror ? -align.first : align.first;
        words(on, withoutFields(from.word(1)), at, from.word(2), turn, align, placed ? placed->scale : 1);
    }
    void drawing(const Node& symbol, NamedPage* on, const Placed& placed) {
        for (const Node& one : symbol.inside) {
            if (one.name == "FIGURE") figure(one, on, placed);
            else if (one.name == "TEXT") text(one, on, placed);
        }
    }
    void bus(const Node& from) {
        NamedPage* on = page(from.word(2));
        const Node* shape = shapeIn(from);
        if (!on || !shape) return;
        const std::vector<Point> run = runOf(piecesOf(*shape));
        for (std::size_t i = 1; i < run.size(); ++i) on->wire(run[i - 1], run[i], "", true);
        if (const Node* place = from.child("SIGLOC")) words(on, withBars(from.of("BUSNAME")), place->place(), place->word(), place->angle(), alignOf(*place));
    }
    // A block stands for another sheet. The nets at it are known on all sheets by their names, so it is a drawing.
    void block(const Node& from) {
        NamedPage* on = page(from.word(2));
        for (const Node& one : from.inside) if (one.name == "FIGURE") figure(one, on, {});
        if (const Node* place = from.child("ATTRLOC")) words(on, from.of("BLOCKNAME"), place->place(), place->word(), place->angle(), alignOf(*place));
        if (on && !from.of("BLOCKNAME").empty()) note("Blocks that stand for a sheet came over as drawings: the nets go from sheet to sheet by their names.");
    }

    // ---- symbols ----

    static PinType typeOf(const std::string& name) {
        static const std::map<std::string, PinType> known = {{"INPUT", PinType::Input}, {"OUTPUT_OR", PinType::OpenCollector}, {"OUTPUT_NOT_OR", PinType::Output}, {"OUTPUT_NOT_NORM_OR", PinType::Output}, {"POWER", PinType::PowerIn},
                                                             {"GROUND", PinType::PowerIn}, {"TRISTATE_BIDIR", PinType::Bidirectional}, {"TRISTATE_INPUT", PinType::Input}, {"TRISTATE_DRIVER", PinType::TriState}};
        const auto found = known.find(name);
        return found == known.end() ? PinType::Passive : found->second;
    }
    void symbol(const Node& from) {
        NamedPage* on = page(from.word(2));
        const auto library = m_library.find(from.word(1));
        if (!on) return;
        if (library == m_library.end()) {
            note("A symbol without its drawing in the library was left out: " + (from.has("COMP") ? from.of("COMP") : from.word()));
            return;
        }
        if (const Node* variant = from.child("VSYMMASTER"); variant && !variant->word(1).empty() && variant->word() != from.word()) {
            note("Variants were left out: the schematic is that of the main one.");
            return;
        }
        const Node& def = *library->second;
        Placed placed = placedAs(from, def.place());
        const Node* variant = from.child("SYMBOLVARIANT");
        const bool supply = variant && variant->has("GLOBALSIGNAL"), port = variant && variant->has("SIGNALREF");

        SchSymbol made;
        made.position = placed.at, made.mirror = placed.mirror;
        // Quarters of a turn are those of the symbol; any other angle is drawn into it.
        const double quarters = std::round(placed.turn / 90);
        const bool even = std::abs(placed.turn - 90 * quarters) < 0.01;
        made.rotation = even ? static_cast<int>(quarters) % 4 * 90 : 0, made.mirror = even && placed.mirror;
        Placed inside = placed;
        inside.at = {};
        if (even) inside.turn = 0, inside.mirror = false;
        SymbolDef& symbol = made.symbol;
        symbol.name = joinedName(def.word(1), def.word(2));
        for (const Node& one : def.inside) {
            if (one.name == "FIGURE") {
                for (const SymbolGraphic& graphic : graphicsOf(one, inside)) symbol.graphics.push_back(graphic);
            } else if (one.name == "TEXT" && !one.word(1).empty()) {
                SymbolGraphic text;
                text.kind = SymbolGraphic::Kind::Text, text.text = withoutFields(one.word(1)), text.radius = static_cast<Coord>(std::llround(static_cast<double>(heightOf(one.word(2))) * inside.scale));
                const auto [across, up] = alignOf(one);
                const double wide = 0.6 * static_cast<double>(text.radius) * static_cast<double>(text.text.size()), t = one.angle() * 3.14159265358979323846 / 180;
                const double x = -across * wide / 2, y = -up * static_cast<double>(text.radius) / 2;   // from its place to its middle
                Point middle = one.place();
                middle.x += static_cast<Coord>(std::llround((x * std::cos(t) - y * std::sin(t)) / inside.scale)), middle.y += static_cast<Coord>(std::llround((x * std::sin(t) + y * std::cos(t)) / inside.scale));
                text.a = inside(middle);
                symbol.graphics.push_back(text);
            }
        }

        const std::string id = from.word(), partId = from.of("PARTREF");
        std::string gate = from.of("GATE");
        const Node* definition = m_parts.definition(partId);
        std::vector<std::string> gates;
        if (definition) for (const Node& one : definition->inside) if (one.name == "GATEDEFINITION") gates.push_back(one.word());
        if (gate.empty()) gate = gates.empty() ? "A" : gates.front();
        bool named = false;
        for (const Node& one : def.inside) {
            if (one.name != "TERMINAL") continue;
            const int terminal = static_cast<int>(one.number());
            SymbolPin pin;
            pin.number = std::to_string(terminal), pin.at = inside(one.place()), pin.length = 0, pin.type = PinType::Passive;
            if (definition) {
                for (const Node& own : definition->inside) {
                    const Node* term = own.name == "PARTDEFINITIONPIN" ? own.child("PINTERM") : nullptr;
                    if (!term || term->word() != gate || static_cast<int>(term->number(1)) != terminal) continue;
                    pin.number = withBars(Parts::numberOf(own)), pin.name = withBars(own.of("PINLABEL")), pin.type = typeOf(own.of("PINTYPE"));
                }
            }
            // What the symbol on the sheet says goes first: gates and pins are swapped there.
            for (const Node& own : from.inside) {
                if (static_cast<int>(own.number()) != terminal) continue;
                if (own.name == "PINNUM" || own.name == "SYMPINNAME") pin.number = withBars(own.word(1));
                else if (own.name == "SYMPINLABEL") pin.name = withBars(own.word(1));
            }
            named = named || !pin.name.empty();
            lead(symbol, pin);
            m_tips[{id, terminal}] = pinPosition(made, pin);
            symbol.pins.push_back(pin);
        }
        symbol.hidePinNames = !named || (definition && definition->has("HIDEPINNAMES")), symbol.hidePinNumbers = definition && definition->has("HIDEPINNAMES");

        if ((supply || port) && !symbol.pins.empty()) {
            const int terminal = m_tips.lower_bound({id, std::numeric_limits<int>::min()})->first.second;
            const auto net = m_netAt.find({id, terminal});
            const std::string said = supply ? variant->of("GLOBALSIGNAL") : std::string();
            const std::string name = net != m_netAt.end() ? net->second : said;
            const Point tip = pinPosition(made, symbol.pins[0]);
            if (name.empty()) return;
            if (port) {
                std::string way = def.word(2);
                std::transform(way.begin(), way.end(), way.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                SchLabel label;
                label.net = name, label.at = tip, label.global = true;
                label.shape = way.find("bi") != std::string::npos ? LabelShape::Bidirectional : way.find("out") != std::string::npos ? LabelShape::Output : way.find("in") != std::string::npos ? LabelShape::Input : LabelShape::Bidirectional;
                on->sheet.labels.push_back(label);
                return;
            }
            symbol.power = true, symbol.prefix = "#PWR", symbol.pins.resize(1), symbol.pins[0].type = PinType::PowerIn, symbol.pins[0].name = name;
            symbol.hidePinNames = symbol.hidePinNumbers = true;
            // The name written into the symbol of the library is written beside it here.
            symbol.graphics.erase(std::remove_if(symbol.graphics.begin(), symbol.graphics.end(), [](const SymbolGraphic& one) { return one.kind == SymbolGraphic::Kind::Text; }), symbol.graphics.end());
            made.reference = "#PWR" + std::to_string(++m_ports), made.value = symbol.value = symbol.name = name;
            on->known.push_back({tip, name});
            on->sheet.symbols.push_back(std::move(made));
            return;
        }
        if (!from.has("COMP") && symbol.pins.empty()) {   // a frame, a title
            drawing(def, on, placed);
            return;
        }
        made.reference = from.of("COMP");
        std::replace_if(made.reference.begin(), made.reference.end(), [](char c) { return c == ' ' || c == '\n' || c == '\t'; }, '_');
        if (made.reference.empty()) made.reference = "X?";
        symbol.prefix = prefixOfReference(made.reference);
        const std::map<std::string, std::string> all = m_parts.fields(partId, &from);
        made.fields = ownFields(all, made.value);
        const std::string kind = m_parts.nameOf(partId);
        if (made.value.empty()) made.value = kind.empty() ? symbol.name : kind;
        else if (!kind.empty()) made.fields.emplace("part", kind);
        const auto said = [&](const char* name) { const auto found = all.find(name); return found == all.end() ? std::string() : found->second; };
        made.footprint = symbol.footprint = joinedName(said("(PartDefinitionReferenceName)"), said("(PartDefinitionAlternateName)"));
        if (gates.size() > 1) {
            const auto found = std::find(gates.begin(), gates.end(), gate);
            symbol.units = static_cast<int>(gates.size()), made.unit = found == gates.end() ? 1 : static_cast<int>(found - gates.begin()) + 1;
        }
        std::size_t index = 0;
        for (const Node& one : def.inside) if (one.name == "TERMINAL") m_pinAt[{id, static_cast<int>(one.number())}] = {made.reference, symbol.pins[index++].number};
        on->sheet.symbols.push_back(std::move(made));
    }
    // A pin is a mere point here. A line that ends in it is drawn as the pin; else it points to the middle of the drawing.
    static void lead(SymbolDef& symbol, SymbolPin& pin) {
        const auto way = [](Point from, Point to) { return std::abs(to.x - from.x) >= std::abs(to.y - from.y) ? (to.x >= from.x ? 0 : 180) : to.y >= from.y ? 90 : 270; };
        for (std::size_t i = 0; i < symbol.graphics.size(); ++i) {
            const SymbolGraphic& one = symbol.graphics[i];
            if (one.kind != SymbolGraphic::Kind::Line || (one.a != pin.at && one.b != pin.at) || (one.a.x != one.b.x && one.a.y != one.b.y)) continue;
            const Point end = one.a == pin.at ? one.b : one.a;
            pin.angle = way(pin.at, end), pin.length = std::abs(end.x - pin.at.x) + std::abs(end.y - pin.at.y);
            symbol.graphics.erase(symbol.graphics.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
        bool any = false;
        Point low, high;
        for (const SymbolGraphic& one : symbol.graphics) for (Point p : graphicCorners(one)) {
            if (!any) low = high = p, any = true;
            low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
        }
        if (!any) return;
        // On an edge of the drawing it looks inwards from there.
        if (pin.at.x <= low.x) pin.angle = 0;
        else if (pin.at.x >= high.x) pin.angle = 180;
        else if (pin.at.y <= low.y) pin.angle = 90;
        else if (pin.at.y >= high.y) pin.angle = 270;
        else pin.angle = way(pin.at, {(low.x + high.x) / 2, (low.y + high.y) / 2});
    }

    // ---- nets ----

    std::optional<Point> placeOf(const Node& net, const std::string& end) const {
        for (const Node& one : net.inside) {
            if (one.word() != end || one.name == "CONN") continue;
            if (one.name == "TERM") {
                const auto tip = m_tips.find({one.word(1), static_cast<int>(one.number(2))});
                return tip == m_tips.end() ? std::nullopt : std::optional<Point>(tip->second);
            }
            if (one.name == "BUSTERM") {
                std::vector<Point> at;
                for (const Node& point : one.inside) if (point.name == "PT") at.push_back(point.point());
                return at.empty() ? std::nullopt : std::optional<Point>(at.back());
            }
            if (one.name == "BLOCKTERM") {
                const auto block = m_blocks.find(one.word(1));
                if (block != m_blocks.end()) for (const Node& term : block->second->inside) if (term.name == "TERMINAL" && term.number() == one.number(2)) return term.place();
                return std::nullopt;
            }
            if (one.has("PT")) return one.place();   // a junction, an end that leads nowhere
        }
        return std::nullopt;
    }
    std::vector<Point> wayOf(const Node& net, const Node& conn) const {
        std::vector<Point> run;
        if (const Node* path = conn.child("PATH")) run = runOf(piecesOf(*path));
        const std::optional<Point> from = placeOf(net, conn.word(0)), to = placeOf(net, conn.word(1));
        if (run.size() < 2) return from && to ? std::vector<Point>{*from, *to} : std::vector<Point>{};
        // An end a hair beside its pin.
        const auto near = [](Point a, Point b) { return a != b && std::hypot(static_cast<double>(a.x - b.x), static_cast<double>(a.y - b.y)) < 100'000; };
        if (from && near(run.front(), *from)) run.insert(run.begin(), *from);
        if (to && near(run.back(), *to)) run.push_back(*to);
        return run;
    }
    void contacts() {
        for (const auto& [key, at] : m_tips) {
            const NamedPage* on = page(m_symbols.at(key.first)->word(2));
            const auto net = m_netAt.find(key);
            if (on) m_contacts[on][{at.x, at.y}].insert(net == m_netAt.end() ? std::string() : net->second);
        }
        for (const Node& net : m_drawing->inside) {
            if (net.name != "NET") continue;
            for (const Node& one : net.inside) {
                if (one.name != "CONN") continue;
                const NamedPage* on = page(one.word(3));
                if (on) for (Point p : wayOf(net, one)) m_contacts[on][{p.x, p.y}].insert(m_names[net.word()]);
            }
        }
    }
    void net(const Node& from) {
        const std::string& name = m_names[from.word()];
        // Where the name of the net is written, and at the ends of connections that are not drawn.
        const auto write = [&](NamedPage* on, Point at) {
            for (const auto& [place, known] : on->known) if (place == at) return;
            for (const SchLabel& label : on->sheet.labels) if (label.at == at) return;
            on->sheet.labels.push_back({name, at, false});
        };
        for (const Node& one : from.inside) {
            if (one.name == "TERM") {
                const std::pair<std::string, int> key{one.word(1), static_cast<int>(one.number(2))};
                if (const auto pin = m_pinAt.find(key); pin != m_pinAt.end()) m_listed[name].push_back(pin->second);
                const auto symbol = m_symbols.find(one.word(1));
                NamedPage* on = symbol == m_symbols.end() ? nullptr : page(symbol->second->word(2));
                const auto tip = m_tips.find(key);
                if (on && tip != m_tips.end() && one.has("SIGLOC") && name[0] != '$') write(on, tip->second);
            } else if (one.name == "BUSTERM") {
                const auto bus = m_buses.find(one.word(1));
                NamedPage* on = bus == m_buses.end() ? nullptr : page(bus->second->word(2));
                std::vector<Point> at;
                for (const Node& point : one.inside) if (point.name == "PT") at.push_back(point.point());
                if (on && at.size() > 1) on->wire(at[1], at[0], name), write(on, at[1]);
            } else if ((one.name == "DANGLER" || one.name == "JPT") && one.has("SIGLOC") && name[0] != '$') {
                if (NamedPage* on = page(one.word(2))) write(on, one.place());
            }
        }
        std::set<std::string> drawn;
        for (const Node& one : from.inside) {
            if (one.name != "CONN") continue;
            NamedPage* on = page(one.word(3));
            const std::vector<Point> run = on ? wayOf(from, one) : std::vector<Point>{};
            if (run.size() < 2) continue;
            // Over the end or the pin of another net it would join the two here: the ends then carry the name.
            bool clear = true;
            for (const auto& [at, nets] : m_contacts[on]) {
                if (nets.size() == 1 && *nets.begin() == name) continue;
                for (std::size_t i = 1; i < run.size() && clear; ++i) clear = !onRun({at.first, at.second}, run[i - 1], run[i]);
                if (!clear) break;
            }
            if (!clear) {
                write(on, run.front()), write(on, run.back());
                continue;
            }
            for (std::size_t i = 1; i < run.size(); ++i) on->wire(run[i - 1], run[i], name);
            drawn.insert(one.word(0)), drawn.insert(one.word(1));
        }
        // A pin no connection leads to belongs to the net by its name.
        std::size_t pins = 0;
        for (const Node& one : from.inside) pins += one.name == "TERM" ? 1 : 0;
        for (const Node& one : from.inside) {
            if (one.name != "TERM" || drawn.count(one.word()) || (pins < 2 && name[0] == '$')) continue;
            const auto symbol = m_symbols.find(one.word(1));
            NamedPage* on = symbol == m_symbols.end() ? nullptr : page(symbol->second->word(2));
            const auto tip = m_tips.find({one.word(1), static_cast<int>(one.number(2))});
            if (on && tip != m_tips.end()) write(on, tip->second);
        }
    }
};

}  // namespace

Schematic importCadstarSchematic(const std::string& text, KicadProjectReport* report) {
    if (!isCadstarSchematic(text)) throw std::runtime_error("This is no schematic of CADSTAR");
    const Node top = archive(text, "CADSTARSCM");
    return Maker(top, report).make();
}

Board importCadstarProject(const std::string& path, KicadProjectReport* report) {
    namespace fs = std::filesystem;
    const fs::path file(path), folder = file.parent_path().empty() ? fs::path(".") : file.parent_path();
    const std::string text = readTextFile(path);
    const bool laid = isCadstarBoard(text);
    if (!laid && !isCadstarSchematic(text)) throw std::runtime_error("This is no archive of CADSTAR");
    Board board;
    board.name = file.stem().string();
    if (laid) importCadstarBoard(text, board, report);
    else board.schematic = importCadstarSchematic(text, report);
    std::error_code error;
    for (const fs::directory_entry& one : fs::directory_iterator(folder, error)) {
        if (!one.is_regular_file(error) || lowerCase(one.path().stem().string()) != lowerCase(file.stem().string()) || lowerCase(one.path().extension().string()) != (laid ? ".csa" : ".cpa")) continue;
        try {
            const std::string other = readTextFile(one.path().string());
            if (laid && isCadstarSchematic(other)) {
                board.schematic = importCadstarSchematic(other, report);
            } else if (!laid && isCadstarBoard(other)) {
                Board made;
                made.name = board.name;
                importCadstarBoard(other, made, report);
                made.schematic = std::move(board.schematic);
                board = std::move(made);
            }
        } catch (const std::exception& trouble) {
            if (report) report->notes.push_back("The file beside it could not be read: " + one.path().filename().string() + ": " + trouble.what());
        }
        break;
    }
    return board;
}

}  // namespace ctrleda::io
