// Schematics of Easy-PC and DesignSpark PCB, and whole projects of them.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <set>

#include "EasyPcParts.h"
#include "TextSheet.h"
#include "ctrleda/core/SchEdit.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/EasyPc.h"

namespace ctrleda::io {

using namespace core;
using namespace easypc;

namespace {

// "N0012", "N0012!Sheet 2!": a name the program gave by itself.
bool automatic(const std::string& name) {
    if (name.size() < 2 || (name[0] != 'N' && name[0] != 'n')) return false;
    std::size_t at = 1;
    while (at < name.size() && std::isdigit(static_cast<unsigned char>(name[at]))) ++at;
    return at > 1 && (at == name.size() || (name[at] == '!' && name.back() == '!' && name.find('!', at + 1) == name.size() - 1));
}

class Maker {
public:
    explicit Maker(KicadProjectReport* report) : m_report(report) {}

    void page(const std::string& name, const Design& design) {
        m_pages.push_back({});
        m_on = &m_pages.back();
        m_on->name = name;
        m_title = m_pages.size() == 1 ? design.title : m_title;
        m_design = &design;
        m_tips.clear(), m_contacts.clear();
        for (const Item* one : those(design.parts, What::ComponentInstance)) component(*one);
        contacts();
        for (const Item* one : those(design.nets, What::Net)) net(*one);
        for (const Item* one : those(design.parts, What::ComponentInstance)) sharedPins(*one);
        for (const Item* one : those(design.buses, What::Bus)) bus(*one);
        for (const Item* one : those(design.coppers, What::Copper)) for (SymbolGraphic& graphic : graphicsOf(*one, {})) m_on->sheet.drawings.push_back(graphic);
        for (const Item* one : those(design.texts, What::FreeText)) words(withBars(one->text), *one, {});
    }
    Schematic make() {
        // A name written on several sheets is one net on all of them.
        std::map<std::string, std::set<const NamedPage*>> on;
        nameNets(m_pages, automatic);
        for (const NamedPage& one : m_pages) {
            for (const SchLabel& label : one.sheet.labels) on[label.net].insert(&one);
            for (const auto& [at, name] : one.known) on[name].insert(&one), on[name].insert(nullptr);
        }
        for (NamedPage& one : m_pages) for (SchLabel& label : one.sheet.labels) label.global = label.global || on[label.net].size() > 1;
        std::vector<std::pair<std::string, Schematic>> all;
        for (NamedPage& one : m_pages) all.push_back({one.name, std::move(one.sheet)});
        Schematic made = pagesTogether(std::move(all));
        made.sheet.title = m_title;
        finishSchematic(made, m_report);
        compareNets(made, m_listed, [&](const std::string& what) { note(what); });
        return made;
    }

private:
    KicadProjectReport* m_report;
    std::vector<NamedPage> m_pages;
    NamedPage* m_on = nullptr;
    const Design* m_design = nullptr;
    std::string m_title;
    struct Tip {
        Point at;
        std::string reference, number;
        const Item* node = nullptr;
    };
    std::map<const Item*, Tip> m_tips;                                                  // placed pad -> its pin on the sheet
    std::map<std::pair<Coord, Coord>, std::set<std::string>> m_contacts;                // where the nets have an end or a corner
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> m_listed;
    std::map<std::string, std::string> m_names;                                        // a name in small letters -> as it was written first
    std::set<std::string> m_said;
    int m_ports = 0;

    void note(const std::string& what) {
        if (m_report && m_said.insert(what).second) m_report->notes.push_back(what);
    }
    // The name of a net: the same whatever its letters are, and one the program gave is of its sheet alone.
    std::string nameOf(const Item& net) {
        if (automatic(net.name)) return m_pages.size() > 1 && net.name.find('!') == std::string::npos ? net.name + "!" + std::to_string(m_pages.size()) + "!" : net.name;
        return m_names.emplace(small(net.name), withBars(net.name)).first->second;
    }

    // ---- drawings ----

    static Coord heightOf(const Item& text) {
        const Item* style = as(text.style, What::TextStyle);
        return style && style->size > 0 ? std::clamp<Coord>(nm(style->size), 300'000, 100'000'000) : 1'500'000;
    }
    static std::vector<SymbolGraphic> graphicsOf(const Item& from, const Placed& placed) {
        std::vector<SymbolGraphic> made;
        std::vector<const Item*> shapes{from.shape};
        if (from.shape) shapes.insert(shapes.end(), from.shape->more.begin(), from.shape->more.end());
        const Coord width = as(from.style, What::LineStyle) ? std::clamp<Coord>(nm(from.style->size), 0, 5'000'000) : 0;
        for (const Item* shape : shapes) {
            std::vector<Piece> pieces = piecesOf(shape);
            for (Piece& one : pieces) one = placed(one);
            const bool filled = from.filled && shape && shape->closed;
            const std::size_t first = made.size();
            if (pieces.size() == 2 && std::abs(pieces[0].sweep) == 180 && pieces[0].sweep == pieces[1].sweep && pieces[0].a == pieces[1].b) {
                made.push_back(circleOf(pieces[0].centre, static_cast<Coord>(std::llround(std::hypot(static_cast<double>(pieces[0].a.x - pieces[0].centre.x), static_cast<double>(pieces[0].a.y - pieces[0].centre.y)))), filled));
            } else {
                const std::vector<Point> run = runOf(pieces);
                const bool straight = std::all_of(pieces.begin(), pieces.end(), [](const Piece& one) { return one.sweep == 0; });
                if (straight && run.size() == 5 && run.front() == run.back() && ((run[0].x == run[1].x && run[1].y == run[2].y && run[2].x == run[3].x && run[3].y == run[0].y) || (run[0].y == run[1].y && run[1].x == run[2].x && run[2].y == run[3].y && run[3].x == run[0].x))) {
                    made.push_back(boxOf(run[0], run[2], filled));
                } else if (filled || (straight && shape && shape->closed && run.size() > 3)) {
                    std::vector<Point> ring = run;
                    while (ring.size() > 1 && ring.front() == ring.back()) ring.pop_back();
                    if (ring.size() >= 3) made.push_back(shapeOf(std::move(ring), filled));
                } else {
                    for (const Piece& one : pieces) {
                        if (one.a == one.b) continue;
                        SymbolGraphic line = lineOf(one.a, one.b);
                        if (const Coord bow = one.bow(); bow != 0) line.kind = SymbolGraphic::Kind::Arc, line.radius = bow;
                        made.push_back(line);
                    }
                }
            }
            for (std::size_t i = first; i < made.size(); ++i) made[i].width = width;
        }
        return made;
    }
    void words(std::string text, const Item& from, const Placed& placed) {
        while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
        if (text.empty()) return;
        double turn = from.angle / 1000.0;
        int across = from.align == 1 ? 1 : from.align == 2 ? 0 : -1;
        turn = placed.turn + (placed.mirror ? 360 - turn : turn);
        if (placed.mirror) across = -across;
        // The place is the foot of the first line.
        const Coord size = heightOf(from), letter = size * 15 / 16;
        const double t = turn * 3.14159265358979323846 / 180;
        Point at = placed(pointOf(from.at));
        at = {at.x - static_cast<Coord>(std::llround(std::sin(t) * static_cast<double>(letter))), at.y + static_cast<Coord>(std::llround(std::cos(t) * static_cast<double>(letter)))};
        m_on->sheet.texts.push_back(noteOf(text, at, size, static_cast<int>(std::lround(turn / 90)) * 90, across, 1));
    }

    // ---- symbols ----

    static bool drawn(const Item& placed) {
        if (placed.shown) return true;
        const std::vector<const Item*> pads = those(placed.pads, What::PadInstance);
        return std::any_of(pads.begin(), pads.end(), [](const Item* pad) { return pad->node != nullptr; });
    }
    // A component without a package, or none of whose pins is a pad.
    static bool onlyDrawn(const Item* laid) {
        if (!laid || laid->name.empty()) return true;
        for (const Item* map : those(laid->pads, What::GateMap)) {
            for (const Item* pin : those(map->pads, What::GatePin)) if (!pin->text.empty() && pin->text != "-1") return false;
            for (const int pad : map->numbers) if (pad != -1) return false;
        }
        return true;
    }
    void component(const Item& from) {
        const Item* of = as(from.symbol, What::Component);
        const Item *laid = of ? as(of->node, What::PcbComponent) : nullptr, *drawnPart = of ? as(of->node2, What::ScmComponent) : nullptr;
        const std::vector<const Item*> gates = those(drawnPart ? drawnPart->pads : nullptr, What::Gate), placings = those(from.pads, What::SymbolInstance);
        std::size_t pins = 0;
        const Item* signal = nullptr;
        for (const Item* placed : placings) for (const Item* pad : those(placed->pads, What::PadInstance)) if (++pins; netOf(pad->node)) signal = netOf(pad->node);
        const bool sheetOnly = onlyDrawn(laid), supply = sheetOnly && gates.size() < 2 && pins == 1 && signal && !automatic(signal->name);
        const Said said = saidOf(from);
        for (const Item* placed : placings) {
            const Item* def = as(placed->symbol, What::Symbol);
            if (!def || !drawn(*placed)) continue;
            if (!placed->shown) note("Gates that were not placed but have nets stand where the file keeps them: " + from.name);
            symbol(from, *placed, *def, laid, placed->number >= 0 && placed->number < static_cast<int>(gates.size()) ? gates[static_cast<std::size_t>(placed->number)] : nullptr, gates.size(), sheetOnly, supply ? signal : nullptr, said);
        }
    }
    void symbol(const Item& from, const Item& placing, const Item& def, const Item* laid, const Item* gate, std::size_t gates, bool sheetOnly, const Item* supply, const Said& said) {
        Placed placed;
        placed.origin = pointOf(def.at), placed.at = pointOf(placing.at), placed.turn = std::fmod(placing.angle / 1000.0 + 720, 360), placed.mirror = placing.mirrored;
        const std::vector<const Item*> pads = those(def.pads, What::FreePad);
        if (pads.empty() && sheetOnly) {   // a frame, a title
            for (const Item* one : those(def.shapes, What::Copper)) for (SymbolGraphic& graphic : graphicsOf(*one, placed)) m_on->sheet.drawings.push_back(graphic);
            for (const Item* one : those(def.texts, What::FreeText)) words(withBars(one->text), *one, placed);
            for (const Item* one : those(placing.positions, What::ValuePosition)) {
                if (!one->shown) continue;
                std::string all;
                for (const auto& [kind, text] : linesOf(*one, from, said, def)) if (kind != 1) all += (all.empty() ? "" : "\n") + text;
                words(all, *one, {});
            }
            return;
        }
        SchSymbol made;
        made.position = placed.at;
        // Quarters of a turn are those of the symbol; any other angle is drawn into it.
        const double quarters = std::round(placed.turn / 90);
        const bool even = std::abs(placed.turn - 90 * quarters) < 0.01;
        made.rotation = even ? static_cast<int>(quarters) % 4 * 90 : 0, made.mirror = even && placed.mirror;
        Placed inside = placed;
        inside.at = {};
        if (even) inside.turn = 0, inside.mirror = false;
        SymbolDef& symbol = made.symbol;
        symbol.name = said.component.empty() ? def.name : said.component;
        for (const Item* one : those(def.shapes, What::Copper)) for (SymbolGraphic& graphic : graphicsOf(*one, inside)) symbol.graphics.push_back(graphic);
        for (const Item* one : those(def.texts, What::FreeText)) {
            if (one->text.empty()) continue;
            SymbolGraphic text;
            text.kind = SymbolGraphic::Kind::Text, text.text = withBars(one->text), text.radius = heightOf(*one);
            const double across = one->align == 1 ? -0.5 : one->align == 2 ? 0 : 0.5, t = one->angle / 1000.0 * 3.14159265358979323846 / 180;
            const double x = across * 0.6 * static_cast<double>(text.radius) * static_cast<double>(text.text.size()), y = 0.56 * static_cast<double>(text.radius);
            Point middle = pointOf(one->at);
            middle.x += static_cast<Coord>(std::llround(x * std::cos(t) - y * std::sin(t))), middle.y += static_cast<Coord>(std::llround(x * std::sin(t) + y * std::cos(t)));
            text.a = inside(middle);
            symbol.graphics.push_back(text);
        }

        std::map<const Item*, const Item*> instances;
        for (const Item* one : those(placing.pads, What::PadInstance)) instances[one->symbol] = one;
        bool names = false, numbers = false;
        std::set<std::string> taken;
        const bool one = supply != nullptr;
        for (const Item* pad : pads) {
            const auto instance = instances.find(pad);
            const Terminal terminal = terminalOf(laid, placing.number, pad->number - 1);
            SymbolPin pin;
            pin.number = withBars(terminal.known && !terminal.number.empty() ? terminal.number : std::to_string(pad->number)), pin.at = inside(pointOf(pad->at)), pin.length = 0;
            // Without a component to say so two pins must not have one number.
            while (!terminal.known && !taken.insert(pin.number).second) pin.number += "'";
            pin.type = terminal.open ? PinType::NoConnect : PinType::Passive;
            if (gate && pad->number >= 1 && pad->number <= static_cast<int>(gate->words.size())) pin.name = withBars(gate->words[static_cast<std::size_t>(pad->number) - 1]);
            leadOf(symbol, pin);
            const Item* on = instance == instances.end() ? nullptr : instance->second;
            if (on) {
                for (const Item* text : those(on->positions, What::ValuePosition)) names = names || (text->shown && (text->types & kPinName)), numbers = numbers || (text->shown && (text->types & kPinNumber));
                if (as(on->pinName, What::PinNameInstance)) names = names || on->pinName->shown;
                if (as(on->pinNumber, What::PinNameInstance)) numbers = numbers || on->pinNumber->shown;
                m_tips[on] = {pinPosition(made, pin), one ? std::string() : referenceOf(from), pin.number, on->node};
                if (terminal.open && !on->node) m_on->sheet.noConnects.push_back(pinPosition(made, pin));
            }
            symbol.pins.push_back(pin);
        }
        symbol.hidePinNames = !names, symbol.hidePinNumbers = !numbers;

        if (supply) {
            const std::string name = nameOf(*supply);
            const Point tip = pinPosition(made, symbol.pins[0]);
            symbol.power = true, symbol.prefix = "#PWR", symbol.pins.resize(1), symbol.pins[0].type = PinType::PowerIn, symbol.pins[0].name = name;
            symbol.hidePinNames = symbol.hidePinNumbers = true;
            symbol.graphics.erase(std::remove_if(symbol.graphics.begin(), symbol.graphics.end(), [](const SymbolGraphic& graphic) { return graphic.kind == SymbolGraphic::Kind::Text; }), symbol.graphics.end());
            made.reference = "#PWR" + std::to_string(++m_ports), made.value = symbol.value = symbol.name = name;
            m_on->known.push_back({tip, name});
            m_on->sheet.symbols.push_back(std::move(made));
            return;
        }
        made.reference = referenceOf(from);
        symbol.prefix = prefixOfReference(made.reference);
        made.value = said.value.empty() ? symbol.name : said.value, made.fields = said.fields;
        if (!said.description.empty()) made.fields.emplace("description", said.description);
        if (laid) made.footprint = symbol.footprint = laid->text;
        if (gates > 1) symbol.units = static_cast<int>(gates), made.unit = std::clamp(placing.number + 1, 1, symbol.units);
        // Where the reference and the value stand.
        const SymbolTexts usual = symbolTexts(made);
        made.hideReference = made.hideValue = true;
        for (const Item* text : those(placing.positions, What::ValuePosition)) {
            if (!text->shown) continue;
            const Item* style = as(text->style, What::TextStyle);
            const Coord step = heightOf(*text) * (style && style->number > 0 ? style->number : 120) / 100;
            const int align = (text->align == 1 ? 1 : text->align == 2 ? 0 : -1) * (text->mirrored ? -1 : 1);
            const std::vector<std::pair<int, std::string>> lines = linesOf(*text, from, said, def);
            for (std::size_t i = 0; i < lines.size(); ++i) {
                if (lines[i].first == 0) continue;
                const bool reference = lines[i].first == 1;
                bool& hidden = reference ? made.hideReference : made.hideValue;
                if (!hidden) continue;
                hidden = false;
                const int turn = ((text->angle / 1000) % 360 + 360) % 360;
                if (turn > 45 && turn < 315) continue;
                const Point at = pointOf(text->at);
                (reference ? made.referenceShift : made.valueShift) = shiftOfText({at.x, at.y + heightOf(*text) * 3 / 16 - step * static_cast<Coord>(i)}, align, reference ? referenceText(made) : made.value, reference ? usual.reference : usual.value, usual.centred);
            }
        }
        m_on->sheet.symbols.push_back(std::move(made));
    }
    static std::string referenceOf(const Item& from) {
        std::string made = from.name;
        std::replace_if(made.begin(), made.end(), [](char c) { return c == ' ' || c == '\n' || c == '\t'; }, '_');
        return made.empty() ? "X?" : made;
    }
    // The lines of a text beside a part: 1 is its reference, 2 its value, 0 something else.
    static std::vector<std::pair<int, std::string>> linesOf(const Item& text, const Item& from, const Said& said, const Item& def) {
        std::vector<std::pair<int, std::string>> made;
        const std::uint64_t shown = text.types & from.types;
        const auto add = [&](int kind, const std::string& what) { if (!what.empty()) made.push_back({kind, withBars(what)}); };
        if (shown & kReference) add(1, from.name);
        if (shown & kComponentName) add(said.value == said.component ? 2 : 0, said.component);
        if (shown & kPackageName) add(0, said.package);
        if (shown & kSymbolName) add(0, def.name);
        if (shown & kDescription) add(0, said.description);
        if (text.types & kValues) for (const auto& [name, value] : said.shown) add(name == "value" ? 2 : 0, value);
        if (text.types & kAttribute) {
            if (small(text.name) == "value") add(2, said.value);
            else for (const auto& [name, value] : said.fields) if (small(name) == small(text.name)) add(0, value);
        }
        return made;
    }

    // ---- nets ----

    void contacts() {
        for (const auto& [pad, tip] : m_tips) {
            const Item* net = netOf(tip.node);
            m_contacts[{tip.at.x, tip.at.y}].insert(net ? nameOf(*net) : std::string());
        }
        for (const Item* net : those(m_design->nets, What::Net)) {
            const std::string name = nameOf(*net);
            for (const Item* one : those(net->shapes, What::Connection)) for (const Point p : wayOf(*one)) m_contacts[{p.x, p.y}].insert(name);
        }
    }
    Point placeOf(const Item& node) const {
        if (const auto tip = m_tips.find(node.symbol); tip != m_tips.end()) return tip->second.at;
        return pointOf(node.at);
    }
    std::vector<Point> wayOf(const Item& connection) const {
        std::vector<Point> run = as(connection.shape, What::Track) ? runOf(piecesOf(connection.shape)) : std::vector<Point>{};
        if (run.size() < 2) return {};
        // An end a hair beside its pin.
        const auto near = [](Point a, Point b) { return a != b && std::hypot(static_cast<double>(a.x - b.x), static_cast<double>(a.y - b.y)) < 100'000; };
        for (const Item* node : {connection.node, connection.node2}) {
            if (!as(node, What::Node)) continue;
            const Point p = placeOf(*node);
            if (near(run.front(), p)) run.insert(run.begin(), p);
            else if (near(run.back(), p)) run.push_back(p);
        }
        return run;
    }
    void write(const std::string& name, Point at) {
        for (const auto& [place, known] : m_on->known) if (place == at) return;
        for (const SchLabel& label : m_on->sheet.labels) if (label.at == at) return;
        m_on->sheet.labels.push_back({name, at, false});
    }
    void net(const Item& from) {
        const std::string name = nameOf(from);
        const std::vector<const Item*> nodes = those(from.pads, What::Node);
        for (const Item* node : nodes) {
            const auto tip = m_tips.find(node->symbol);
            if (tip != m_tips.end() && !tip->second.reference.empty()) m_listed[name].push_back({tip->second.reference, tip->second.number});
            if (as(node->texts, What::NetName) && node->texts->shown && !automatic(name)) write(name, placeOf(*node));
            if (const Item* end = as(node->symbol, What::BusTerminal)) m_on->wire(pointOf(end->at), pointOf(end->other), name);
        }
        std::set<const Item*> reached;
        for (const Item* one : those(from.shapes, What::Connection)) {
            const std::vector<Point> run = wayOf(*one);
            if (run.size() < 2) continue;
            // Over the end or the pin of another net it would join the two here: the ends then carry the name.
            bool clear = true;
            for (const auto& [at, nets] : m_contacts) {
                if (nets.size() == 1 && *nets.begin() == name) continue;
                for (std::size_t i = 1; i < run.size() && clear; ++i) clear = !onRun({at.first, at.second}, run[i - 1], run[i]);
                if (!clear) break;
            }
            if (!clear) {
                write(name, run.front()), write(name, run.back());
                continue;
            }
            for (std::size_t i = 1; i < run.size(); ++i) m_on->wire(run[i - 1], run[i], name);
            reached.insert(one->node), reached.insert(one->node2);
        }
        // A pin no wire leads to belongs to the net by its name.
        std::size_t pins = 0;
        for (const Item* node : nodes) pins += m_tips.count(node->symbol);
        for (const Item* node : nodes) if (const auto tip = m_tips.find(node->symbol); tip != m_tips.end() && !reached.count(node) && (pins > 1 || !automatic(name))) write(name, tip->second.at);
    }
    // A pin several gates have is one pin, on the net of the gate whose wire comes to it.
    void sharedPins(const Item& from) {
        std::map<std::string, const Item*> nets;
        for (int round = 0; round < 2; ++round) {
            for (const Item* placed : those(from.pads, What::SymbolInstance)) {
                for (const Item* pad : those(placed->pads, What::PadInstance)) {
                    const auto tip = m_tips.find(pad);
                    if (tip == m_tips.end() || tip->second.reference.empty()) continue;
                    if (const Item* net = netOf(pad->node); net && round == 0) nets.emplace(tip->second.number, net);
                    if (round == 1 && !pad->node) if (const auto net = nets.find(tip->second.number); net != nets.end()) write(nameOf(*net->second), tip->second.at);
                }
            }
        }
    }
    void bus(const Item& from) {
        const std::vector<Point> run = runOf(piecesOf(from.shape));
        for (std::size_t i = 1; i < run.size(); ++i) m_on->wire(run[i - 1], run[i], "", true);
        for (const Item* one : those(from.positions, What::ValuePosition)) if (one->shown) words(withBars(from.name), *one, {});
    }
};

std::optional<std::string> wholeFile(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return std::nullopt;
    return readTextFile(path.string());
}

}  // namespace

bool isEasyPcSchematic(const std::string& bytes) { return kindOfFile(bytes) == 2; }

Schematic importEasyPcSchematic(const std::string& bytes, KicadProjectReport* report) {
    if (!isEasyPcSchematic(bytes)) throw std::runtime_error("This is no schematic of Easy-PC or DesignSpark PCB");
    const Design design = readDesign(bytes);
    Maker maker(report);
    maker.page("", design);
    return maker.make();
}

bool isEasyPcProject(const std::string& bytes) {
    // Four bytes without anything, the form, then the boards.
    if (bytes.size() < 12 || bytes.compare(0, 4, std::string(4, '\0')) != 0 || bytes[4] > 6 || bytes[5] != 0 || bytes[6] != 0 || bytes[7] != 0) return false;
    return bytes.find("CProjectItem") != std::string::npos;
}

Board importEasyPcProject(const std::string& path, KicadProjectReport* report) {
    namespace fs = std::filesystem;
    const fs::path file(path), folder = file.parent_path().empty() ? fs::path(".") : file.parent_path();
    const std::string bytes = readTextFile(path);
    // A file by its name whatever its letters are: it comes from Windows.
    const auto beside = [&](const std::string& name) -> std::optional<fs::path> {
        std::string plain = name;
        std::replace(plain.begin(), plain.end(), '\\', '/');
        const fs::path wanted = folder / fs::path(plain);
        std::error_code error;
        if (fs::is_regular_file(wanted, error)) return wanted;
        for (const fs::directory_entry& one : fs::directory_iterator(wanted.parent_path(), error)) if (small(one.path().filename().string()) == small(wanted.filename().string())) return one.path();
        return std::nullopt;
    };
    const auto trouble = [&](const std::string& name, const std::string& why) {
        if (report) report->notes.push_back("The file beside it could not be read: " + name + ": " + why);
    };
    Board board;
    board.name = file.stem().string();
    std::vector<std::string> boards, sheets;
    if (isEasyPcProject(bytes)) {
        std::tie(boards, sheets) = readProject(bytes);
    } else if (isEasyPcBoard(bytes)) {
        importEasyPcBoard(bytes, board, report);
        sheets = {file.stem().string() + ".sch"};
    } else if (isEasyPcSchematic(bytes)) {
        boards = {file.stem().string() + ".pcb"}, sheets = {file.filename().string()};
    } else {
        throw std::runtime_error("This is no file of Easy-PC or DesignSpark PCB");
    }
    const bool project = isEasyPcProject(bytes);
    bool any = !boards.empty() ? false : !project;
    for (const std::string& name : boards) {
        const std::optional<fs::path> found = beside(name);
        const std::optional<std::string> content = found ? wholeFile(*found) : std::nullopt;
        if (!content || !isEasyPcBoard(*content)) {
            if (project && report) report->notes.push_back("A file the project names is not beside it: " + name);
            continue;
        }
        try {
            Board made;
            made.name = board.name;
            importEasyPcBoard(*content, made, report);
            board = std::move(made), any = true;
        } catch (const std::exception& error) {
            trouble(name, error.what());
        }
        break;
    }
    Maker maker(report);
    int pages = 0;
    std::vector<Design> designs;
    designs.reserve(sheets.size());
    for (const std::string& name : sheets) {
        const std::optional<fs::path> found = beside(name);
        const std::optional<std::string> content = found ? wholeFile(*found) : std::nullopt;
        if (!content || !isEasyPcSchematic(*content)) {
            if (project && report) report->notes.push_back("A file the project names is not beside it: " + name);
            continue;
        }
        try {
            designs.push_back(readDesign(*content));
        } catch (const std::exception& error) {
            if (sheets.size() == 1 && !any) throw;
            trouble(name, error.what());
            continue;
        }
        maker.page(found->stem().string(), designs.back()), ++pages;
    }
    if (pages > 0) board.schematic = maker.make();
    if (pages == 0 && !any) throw std::runtime_error("The files of the project are not beside it");
    return board;
}

}  // namespace ctrleda::io
